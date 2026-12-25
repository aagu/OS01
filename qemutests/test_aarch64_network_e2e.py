#!/usr/bin/env python3
"""Harness guard tests for qemutests/aarch64_network_e2e.py."""

import sys
import unittest
from pathlib import Path

TEST_MANIFEST = {
    "id": "test_aarch64_network_e2e",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["test_framework.aarch64_runners.unit"],
}

_ROOT = Path(__file__).resolve().parents[1]
if str(_ROOT) not in sys.path:
    sys.path.insert(0, str(_ROOT))

from qemutests import aarch64_network_e2e as runner  # noqa: E402

BOOT_HEAD = "\n".join([
    "[0.100] kernel: boot",
    "init-created pid=1",
    "init: phase SYSINIT",
    "",
])

SMP_LINES = "\n".join([
    "[smp] cpu=0 online mpidr=0x0",
    "[smp] cpu=1 online mpidr=0x1",
    "[smp] requested=2 online=2 status=PASS",
    "",
])

NET_IRQ = "\n".join([
    "net: registered eth0 (MAC 52:54:00:12:34:56, link up)",
    "virtio-net-mmio: eth0 @ 0xa003e00 MAC 52:54:00:12:34:56 irq=79 "
    "trigger=edge irq_mode=irq rxq=64 txq=64",
    "net: eth0 netif up",
    "net: eth0 dhcp_start rc=0",
    "net: stack online with 1 active adapter(s)",
    "",
])

NET_POLL = "\n".join([
    "virtio-net-mmio: 0xa003e00 irq=0 unavailable (-22); polling",
    "net: registered eth0 (MAC 52:54:00:12:34:56, link up)",
    "virtio-net-mmio: eth0 @ 0xa003e00 MAC 52:54:00:12:34:56 irq=0 "
    "trigger=none irq_mode=poll rxq=64 txq=64",
    "net: eth0 netif up",
    "net: eth0 dhcp_start rc=0",
    "net: stack online with 1 active adapter(s)",
    "",
])

NETTEST_ALL_PASS = "\n".join([
    "BusyBox v1.36.1 (2026-12-05 00:00:00 UTC) built-in shell (ash)",
    "# /bin/nettest; echo nettest-exit=$?; cat /proc/netstat; echo netstat-done",
    "[NET TEST] starting",
    "[NET TEST] DHCP: PASS",
    "[NET TEST] UDP: PASS",
    "[NET TEST] DNS: PASS",
    "[NET TEST] TCP: PASS",
    "[NET TEST] tcp_nonblock: PASS",
    "[NET TEST] shutdown: PASS",
    "[NET TEST] wget: PASS",
    "[NET TEST] socket_exit: PASS",
    "[NET TEST] sock_eintr: PASS",
    "[NET TEST] accept_ready",
    "[NET TEST] sock_accept_eintr: PASS",
    "[NET TEST] sock_masked: PASS",
    "Connecting to 10.0.2.2:18081 (10.0.2.2:18081)",
    "wget: download timed out",
    "[NET TEST] wget_stalled: PASS",
    "[NET TEST] RESULT: 12 passed, 0 failed",
    "nettest-exit=0",
    "",
])

NETSTAT_IRQ = "\n".join([
    "irq_wakes 59",
    "timer_wakes 66",
    "irq_rx_frames 52",
    "timer_rx_frames 0",
    "dev eth0 irq_mode=irq irq_count=59",
    "netstat-done",
    "",
])

NETSTAT_POLL = "\n".join([
    "irq_wakes 0",
    "timer_wakes 84",
    "irq_rx_frames 0",
    "timer_rx_frames 34",
    "dev eth0 irq_mode=poll irq_count=0",
    "netstat-done",
    "",
])

GOOD_HOST = {
    "accept_host_port": 40005,
    "accept_connected": True,
    "stalled_http_requested": True,
    "error": None,
}


def _up_irq_serial() -> str:
    return BOOT_HEAD + NET_IRQ + NETTEST_ALL_PASS + NETSTAT_IRQ


def _up_poll_serial() -> str:
    return BOOT_HEAD + NET_POLL + NETTEST_ALL_PASS + NETSTAT_POLL


def _smp_irq_serial() -> str:
    return BOOT_HEAD + SMP_LINES + NET_IRQ + NETTEST_ALL_PASS + NETSTAT_IRQ


class Aarch64NetworkE2ETests(unittest.TestCase):
    def test_up_irq_passes(self):
        self.assertEqual(
            runner.validate_run(_up_irq_serial(), "up-irq", GOOD_HOST), []
        )

    def test_up_poll_passes(self):
        self.assertEqual(
            runner.validate_run(_up_poll_serial(), "up-poll", GOOD_HOST), []
        )

    def test_smp_irq_passes(self):
        self.assertEqual(
            runner.validate_run(_smp_irq_serial(), "smp-irq", GOOD_HOST), []
        )

    def test_missing_dns_case_fails(self):
        text = _up_irq_serial().replace(
            "[NET TEST] DNS: PASS", "[NET TEST] DNS: FAIL"
        ).replace(
            "[NET TEST] RESULT: 12 passed, 0 failed",
            "[NET TEST] RESULT: 10 passed, 1 failed",
        ).replace("nettest-exit=0", "nettest-exit=1")
        errors = runner.validate_run(text, "up-irq", GOOD_HOST)
        self.assertTrue(any("DNS: PASS" in e for e in errors))
        self.assertTrue(any("12 passed, 0 failed" in e for e in errors))
        self.assertTrue(any("nettest-exit=1" in e for e in errors))

    def test_missing_download_timed_out_fails(self):
        text = _up_irq_serial().replace("wget: download timed out\n", "")
        errors = runner.validate_run(text, "up-irq", GOOD_HOST)
        self.assertTrue(any("download timed out" in e for e in errors))

    def test_missing_accept_ready_fails(self):
        text = _up_irq_serial().replace("[NET TEST] accept_ready\n", "")
        errors = runner.validate_run(text, "up-irq", GOOD_HOST)
        self.assertTrue(any("accept_ready" in e for e in errors))

    def test_host_missing_accept_or_stalled_fails(self):
        bad_accept = dict(GOOD_HOST, accept_connected=False)
        errors = runner.validate_run(_up_irq_serial(), "up-irq", bad_accept)
        self.assertTrue(any("hostfwd" in e for e in errors))

        bad_stalled = dict(GOOD_HOST, stalled_http_requested=False)
        errors = runner.validate_run(_up_irq_serial(), "up-irq", bad_stalled)
        self.assertTrue(any("stalled HTTP" in e for e in errors))

    def test_up_irq_rejects_zero_irq_attribution(self):
        text = _up_irq_serial().replace("irq_rx_frames 52", "irq_rx_frames 0")
        errors = runner.validate_run(text, "up-irq", GOOD_HOST)
        self.assertTrue(any("irq_rx_frames > 0" in e for e in errors))

        text2 = _up_irq_serial().replace("irq_count=59", "irq_count=0")
        errors2 = runner.validate_run(text2, "up-irq", GOOD_HOST)
        self.assertTrue(any("irq_count > 0" in e for e in errors2))

    def test_up_poll_rejects_irq_activity_or_zero_timer_rx(self):
        text = _up_poll_serial().replace("irq_wakes 0", "irq_wakes 2")
        errors = runner.validate_run(text, "up-poll", GOOD_HOST)
        self.assertTrue(any("irq_wakes == 0" in e for e in errors))

        text2 = _up_poll_serial().replace(
            "timer_rx_frames 34", "timer_rx_frames 0"
        )
        errors2 = runner.validate_run(text2, "up-poll", GOOD_HOST)
        self.assertTrue(any("timer_rx_frames > 0" in e for e in errors2))

        text3 = _up_poll_serial().replace(
            "virtio-net-mmio: 0xa003e00 irq=0 unavailable (-22); polling\n", ""
        )
        errors3 = runner.validate_run(text3, "up-poll", GOOD_HOST)
        self.assertTrue(any("unavailable (-22); polling" in e for e in errors3))

    def test_smp_irq_requires_secondary_cpu_online(self):
        text = _smp_irq_serial().replace("[smp] cpu=1 online mpidr=0x1\n", "")
        errors = runner.validate_run(text, "smp-irq", GOOD_HOST)
        self.assertTrue(any("cpu=1 online" in e for e in errors))

    def test_panic_line_fails(self):
        text = _up_irq_serial() + "KERNEL PANIC: late fault\n"
        errors = runner.validate_run(text, "up-irq", GOOD_HOST)
        self.assertTrue(any("fatal/panic" in e for e in errors))

    def test_strip_virtio_mmio_interrupts_dts(self):
        sample_dts = """\
/dts-v1/;
/ {
    pl011@9000000 {
        compatible = "arm,pl011";
        interrupts = <0x00 0x01 0x04>;
    };
    virtio_mmio@a003c00 {
        dma-coherent;
        interrupts = <0x00 0x2e 0x01>;
        reg = <0x00 0xa003c00 0x00 0x200>;
        compatible = "virtio,mmio";
    };
    virtio_mmio@a003e00 {
        dma-coherent;
        interrupts = <0x00 0x2f 0x01>;
        reg = <0x00 0xa003e00 0x00 0x200>;
        compatible = "virtio,mmio";
    };
};
"""
        patched, count = runner.strip_virtio_mmio_interrupts_dts(sample_dts)
        self.assertEqual(count, 2)
        self.assertIn("interrupts = <0x00 0x01 0x04>;", patched)
        self.assertNotIn("0x2e", patched)
        self.assertNotIn("0x2f", patched)

        with self.assertRaises(RuntimeError):
            runner.strip_virtio_mmio_interrupts_dts(
                "/ { pl011@9000000 { interrupts = <0 1 4>; }; };\n"
            )

    def test_parse_netstat(self):
        stats = runner.parse_netstat(NETSTAT_IRQ)
        self.assertEqual(stats["irq_wakes"], 59)
        self.assertEqual(stats["timer_wakes"], 66)
        self.assertEqual(stats["irq_rx_frames"], 52)
        self.assertEqual(stats["timer_rx_frames"], 0)
        self.assertEqual(
            stats["devs"]["eth0"], {"irq_mode": "irq", "irq_count": 59}
        )


if __name__ == "__main__":
    unittest.main()
