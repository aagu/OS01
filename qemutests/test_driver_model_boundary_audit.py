#!/usr/bin/env python3
"""RED unit tests for the ARCH-9 driver model boundary audit.

The brief's RED phase, kept whole:

  * ``test_syscall_compat_entry`` — ``make -n OS01_SYSTEST=1 test-syscall``
    must succeed and pass through to
    ``make OS01_SYSTEST=1 test-qemu SUITE=systest``. Omitting
    ``OS01_SYSTEST=1`` or mixing ``KERNEL_SELFTEST=1`` must exit
    non-zero at parse time.

  * ``test_detects_forbidden_dependencies`` — one table-driven
    method with one subTest per violation rule, each on its own fixture
    root:

    - ``detects_ahci_dependency`` — injecting a forbidden
      ``port_num`` reference in a temporary ``kernel/block/`` fixture
      must make the auditor exit non-zero.

    - ``detects_legacy_nic_globals`` — injecting
      ``os01_netif`` in a temporary ``kernel/net/`` fixture (a file
      that is NOT the whitelisted historical shim) must make the auditor
      exit non-zero.

    - ``detects_x86_pci_leak`` — injecting an x86 inline
      (``outb``/``outl``/...) in a temporary ``kernel/bus/pci/``
      fixture must make the auditor exit non-zero.

  * ``test_allows_arch_backend`` — valid arch-backend code and normal
    strings pass.

The fixtures live in ``tempfile.mkdtemp()`` trees so they never
disturb the real kernel sources. The auditor accepts ``--root`` so
each test can target a different fake repo.
"""
from __future__ import annotations

import os
import shutil
import subprocess
import tempfile
import textwrap
import unittest
from pathlib import Path

TEST_MANIFEST = {
    "id": "test_driver_model_boundary_audit",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["test_framework.audit_runners.unit"],
}

WORKTREE_ROOT = Path(__file__).resolve().parent.parent
AUDIT_SCRIPT = WORKTREE_ROOT / "qemutests" / "driver_model_boundary_audit.py"


def run_audit(*, root: Path) -> subprocess.CompletedProcess:
    """Run the boundary audit against ``root`` and capture output."""
    return subprocess.run(
        ["python3", str(AUDIT_SCRIPT), "--root", str(root)],
        cwd=WORKTREE_ROOT, capture_output=True, text=True, timeout=60,
    )


def run_make(*args, env=None) -> subprocess.CompletedProcess:
    full_env = dict(os.environ)
    if env:
        full_env.update(env)
    return subprocess.run(
        ["make", "--no-print-directory", *args],
        cwd=WORKTREE_ROOT, env=full_env,
        capture_output=True, text=True, timeout=120,
    )


def _write(rel: str, content: str) -> Path:
    """Helper for fixture creation: returns the parent of the leaf."""
    parent = rel.rsplit("/", 1)[0] if "/" in rel else ""
    return Path(parent)


class TestDriverModelBoundaryAudit(unittest.TestCase):
    """Auditor-detectability tests (3 violation rules + 1 negative)."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="arch9-boundary-"))

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def _write(self, rel: str, content: str,
               root: Path | None = None) -> None:
        base = self.tmp if root is None else root
        full = base / rel
        full.parent.mkdir(parents=True, exist_ok=True)
        full.write_text(textwrap.dedent(content))

    def test_detects_forbidden_dependencies(self):
        """Every forbidden dependency must be detected by the auditor.

        One subTest per violation rule; the auditor must exit non-zero
        and name both the rule that fired and the offending file:

        * ``detects_ahci_dependency`` — the generic block layer must
          stay AHCI-agnostic; `port_num` belongs to the AHCI driver
          only;
        * ``detects_legacy_nic_globals`` — `os01_netif` in a file
          that is NOT the whitelisted historical shim (kernel/net/lwip.c
          is generic) is a violation;
        * ``detects_x86_pci_leak`` — generic PCI bus code must not
          use x86 port-IO primitives.
        """
        cases = [
            ("detects_ahci_dependency", "kernel/block/blockdev.c",
             """
                #include <block/blockdev.h>
                int ahci_probe(void) {
                    int port_num = 0;
                    return port_num;
                }
            """,
             "ahci_port_num_in_block", "kernel/block/blockdev.c",
             "port_num in kernel/block/"),
            ("detects_legacy_nic_globals", "kernel/net/lwip.c",
             """
                #include <net/lwip.h>
                static struct netif os01_netif;
                int lwip_init(void) { return 0; }
            """,
             "legacy_os01_netif", "kernel/net/lwip.c",
             "os01_netif in kernel/net/lwip.c"),
            ("detects_x86_pci_leak", "kernel/bus/pci/core.c",
             """
                #include <bus/pci/pci.h>
                int pci_config_read(struct pci_device *pdev, int off, uint32_t *out) {
                    outb(0x80, 0x00);  /* x86 debug port; should not appear here */
                    *out = 0;
                    return 0;
                }
            """,
             "x86_leak_in_generic_pci", "kernel/bus/pci/core.c",
             "x86 inlines in kernel/bus/"),
            ("detects_serial_x86_leak", "kernel/include/driver/serial.h",
             """
                #ifndef DRIVER_SERIAL_H
                #define DRIVER_SERIAL_H
                #define SERIAL_COM1 0x3f8
                #endif
            """,
             "serial_x86_leak", "kernel/include/driver/serial.h",
             "SERIAL_COM1 in arch-neutral serial.h"),
            ("detects_uart_hw_type_dispatch", "kernel/driver/uart_pl011.c",
             """
                #include <driver/uart.h>
                int pl011_rx_ready(struct uart_port *p) {
                    if (aarch64_uart_is_geni()) return 0;
                    return p != 0;
                }
            """,
             "uart_hw_type_dispatch", "kernel/driver/uart_pl011.c",
             "GENI dispatch in pure uart_pl011 driver"),
            ("detects_neutral_include_aarch64", "kernel/core/foo.c",
             """
                #include <arch/aarch64/boot_percpu.h>
                int foo(void) { return 0; }
            """,
             "neutral_include_aarch64", "kernel/core/foo.c",
             "#include <arch/aarch64/*> in neutral kernel code"),
            ("detects_top_include_arch_prefixed", "kernel/include/arch/aarch_percpu.h",
             """
                #ifndef _ARCH_AARCH64_BOOT_PERCPU_H
                #define _ARCH_AARCH64_BOOT_PERCPU_H
                #endif
            """,
             "top_include_arch_specific", "kernel/include/arch/aarch_percpu.h",
             "arch-prefixed header in top-level kernel/include/arch/"),
            ("detects_top_include_x86_prefixed", "kernel/include/arch/x86_apic.h",
             """
                #ifndef _ARCH_X86_APIC_H
                #define _ARCH_X86_APIC_H
                #endif
            """,
             "top_include_arch_specific", "kernel/include/arch/x86_apic.h",
             "x86-prefixed header in top-level kernel/include/arch/"),
            ("detects_top_include_unguarded_arch_subdir", "kernel/include/arch/boot_slot.h",
             """
                #include <arch/aarch64/boot_offsets.h>
                int foo(void);
            """,
             "top_include_arch_specific", "kernel/include/arch/boot_slot.h",
             "unguarded <arch/aarch64/*> include in top-level kernel/include/arch/"),
            ("detects_neutral_kernel_arch_ifdef", "kernel/driver/foo.c",
             """
                #ifdef __aarch64__
                int foo(void) { return 1; }
                #endif
            """,
             "neutral_kernel_arch_ifdef", "kernel/driver/foo.c",
             "arch #ifdef in arch-neutral kernel/driver/foo.c"),
            # The framebuffer writer lease in kernel/core/printk.c is gated
            # by the OS01_HAS_FB_WRITER_LEASE capability, never by a bare
            # architecture condition: a restored #ifdef __x86_64__ or
            # #if defined(__aarch64__) there must be rejected again.
            ("detects_printk_arch_ifdef_x86", "kernel/core/printk.c",
             """
                #ifdef __x86_64__
                #define PRINTK_FB_WRITER_LEASE 1
                #endif
            """,
             "neutral_kernel_arch_ifdef", "kernel/core/printk.c",
             "arch #ifdef restored in kernel/core/printk.c"),
            ("detects_printk_arch_ifdef_aarch64", "kernel/core/printk.c",
             """
                #if defined(__aarch64__)
                #define PRINTK_FB_WRITER_LEASE 1
                #endif
            """,
             "neutral_kernel_arch_ifdef", "kernel/core/printk.c",
             "arch #if defined(__aarch64__) restored in kernel/core/printk.c"),
        ]
        for name, rel, content, rule, offender, hint in cases:
            with self.subTest(case=name):
                # Each case gets its own fixture root: a violation from
                # an earlier case must not make the later ones pass.
                root = self.tmp / name
                root.mkdir(parents=True, exist_ok=True)
                self._write(rel, content, root=root)
                r = run_audit(root=root)
                self.assertNotEqual(
                    r.returncode, 0,
                    f"auditor must reject {hint}\n"
                    f"stdout: {r.stdout}\nstderr: {r.stderr}",
                )
                self.assertIn(rule, r.stderr,
                               "violation must name the rule that fired")
                self.assertIn(offender, r.stderr,
                               "violation must name the offending file")

    def test_allows_arch_backend(self):
        # Valid backend code in the generic block / net / bus paths
        # plus a normal string that mentions "os01_netif" as a doc
        # comment must not trigger false positives.
        self._write("kernel/block/blockdev.c", """
            #include <block/blockdev.h>
            /* The block layer is AHCI-agnostic. */
            int block_device_register(void) {
                return 0;
            }
        """)
        self._write("kernel/net/net.c", """
            /* Historical note: the pre-ARCH-9 single-instance
             * struct netif `os01_netif` global was removed in Task 9.
             * This file is now a thin shim; the symbol is NOT used. */
            #include <net/net.h>
            int net_poll_rx(void) { return 0; }
        """)
        self._write("kernel/bus/pci/core.c", """
            #include <bus/pci/pci.h>
            /* Generic PCI core — no x86 inlines here. */
            int pci_enumerate(void) { return 0; }
        """)
        self._write("kernel/driver/serial_core.c", """
            #include <driver/uart.h>
            /* Arch-neutral serial core dispatching via uart_ops. */
            int serial_core_putc_stub(struct uart_port *p, char c) {
                return p->ops->putc_polled(p, c);
            }
        """)
        self._write("kernel/tty/tty.c", """
            #include <tty/tty.h>
            /* io_wait_node is a task wait-queue list field. */
            int tty_wait_stub(int io_wait_node) { return io_wait_node; }
        """)
        self._write("kernel/include/arch/spinlock.h", """
            #if defined(__x86_64__)
            #include <arch/x86_64/spinlock.h>
            #elif defined(__aarch64__)
            #include <arch/aarch64/spinlock.h>
            #endif
        """)
        r = run_audit(root=self.tmp)
        self.assertEqual(
            r.returncode, 0,
            f"auditor must accept valid backend code\n"
            f"stdout: {r.stdout}\nstderr: {r.stderr}",
        )


class TestSyscallCompatEntry(unittest.TestCase):
    """``make OS01_SYSTEST=1 test-syscall`` is the single retained
    alias exception (brief, AGENTS.md line 60 + 70). It must:

      - parse-time-error when ``OS01_SYSTEST`` is not 1
      - parse-time-error when ``KERNEL_SELFTEST`` is 1
      - pass through (under ``make -n``) to
        ``test-qemu SUITE=systest`` with ``OS01_SYSTEST=1``
    """

    def test_top_level_systest_required(self):
        # Without OS01_SYSTEST=1, the alias must refuse at parse time
        # so a user mistake aborts before any build.
        r = run_make("-n", "test-syscall")
        self.assertNotEqual(
            r.returncode, 0,
            f"test-syscall without OS01_SYSTEST=1 must abort\n"
            f"stdout: {r.stdout}\nstderr: {r.stderr}",
        )
        out = r.stderr + r.stdout
        self.assertTrue(
            "OS01_SYSTEST" in out or "test-syscall" in out,
            f"error must mention OS01_SYSTEST or test-syscall: {out[:400]!r}",
        )

    def test_kernel_selftest_refused(self):
        # OS01_SYSTEST=1 + KERNEL_SELFTEST=1 must abort because the
        # two suites are intentionally independent (see AGENTS.md
        # line 70: in-kernel selftests spawn kthreads which
        # interfere with systest's fork+exec+waitpid test).
        r = run_make("-n", "OS01_SYSTEST=1", "KERNEL_SELFTEST=1", "test-syscall")
        self.assertNotEqual(
            r.returncode, 0,
            f"test-syscall must refuse KERNEL_SELFTEST=1\n"
            f"stdout: {r.stdout}\nstderr: {r.stderr}",
        )
        out = r.stderr + r.stdout
        self.assertTrue(
            "KERNEL_SELFTEST" in out or "test-syscall" in out,
            f"error must mention KERNEL_SELFTEST or test-syscall: {out[:400]!r}",
        )

    def test_systest_passes_through_to_test_qemu(self):
        # With OS01_SYSTEST=1 set and KERNEL_SELFTEST not 1, the
        # alias's dry-run must print the recursive make call to
        # `test-qemu SUITE=systest` (the brief's underlying bucket
        # entry, no other alias layered above it). The dry-run may
        # execute the recursive $(MAKE) line per GNU Make's
        # recursive-make convention; the test therefore only checks
        # the printed recipe content rather than the exit code,
        # matching the test_arch9_build_contract.test_driver_model
        # _suite_in_case_statement pattern.
        r = run_make("-n", "OS01_SYSTEST=1", "test-syscall")
        out = r.stdout + r.stderr
        # The recursive call uses `$(MAKE) OS01_SYSTEST=1 test-qemu
        # SUITE=systest`; under -n the printed line still shows the
        # SUITE=systest arg verbatim.
        self.assertIn(
            "SUITE=systest", out,
            f"test-syscall must pass through to test-qemu SUITE=systest; "
            f"missing in: {out[:600]!r}",
        )
        self.assertIn(
            "test-qemu", out,
            f"test-syscall must reach test-qemu target; "
            f"missing in: {out[:600]!r}",
        )


if __name__ == "__main__":
    unittest.main(verbosity=2)
