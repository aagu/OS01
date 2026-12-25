#!/usr/bin/env python3
"""Link-time contract and symbol-isolation tests for ABS-D2.

Verifies without reading kernel source text (compliant with testing-policy §7):
1. Arch-neutral ``kernel/intr/`` and ``kernel/include/intr/`` contain no
   x86 256-vector dispatch file or symbols, while
   ``kernel/arch/x86_64/intr/vector_dispatch.c`` exports
   ``x86_handle_registered_irq``, ``intr_handler_table``, and
   ``intr_handler_param``.
2. ``kernel/intr/arch_irq_hooks.c`` provides weak defaults ONLY for the
   4 identity/prepare helpers and defines NO weak stub for mandatory
   strong contracts ``arch_irq_select_controller`` or ``arch_irq_dispatch``.
3. Omitting ``arch_irq_select_controller`` or ``arch_irq_dispatch`` causes
   a deterministic link-time ``undefined symbol`` error with ``ld.lld``,
   while providing strong backends links cleanly (exit 0).
"""

from __future__ import annotations

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TEST_MANIFEST = {
    "id": "arch-irq-link-contract",
    "layer": "harness",
    "subsystem": "intr",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["test_framework.build_contract.unit"],
}

REPO_ROOT = Path(__file__).resolve().parent.parent

_HOST_COMPILE_FLAGS = [
    "-DOS01_HOST_TEST",
    f"-I{REPO_ROOT / 'kernel' / 'include'}",
    f"-I{REPO_ROOT / 'libc' / 'include'}",
    f"-I{REPO_ROOT / 'hosttests' / 'include'}",
]


def _have_toolchain() -> bool:
    return all(shutil.which(t) is not None for t in ("clang", "llvm-nm", "ld.lld"))


def _compile_obj(src: Path, obj: Path) -> None:
    cmd = ["clang", "-O0", "-c", *_HOST_COMPILE_FLAGS, str(src), "-o", str(obj)]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise AssertionError(
            f"compile failed ({res.returncode}): {' '.join(cmd)}\n"
            f"stdout:\n{res.stdout}\nstderr:\n{res.stderr}"
        )


def _nm_symbols(obj: Path) -> dict[str, set[str]]:
    res = subprocess.run(["llvm-nm", str(obj)], capture_output=True, text=True, check=True)
    syms: dict[str, set[str]] = {}
    for line in res.stdout.splitlines():
        parts = line.split()
        if len(parts) == 2:
            sym_type, name = parts
        elif len(parts) >= 3:
            sym_type, name = parts[1], parts[2]
        else:
            continue
        syms.setdefault(name, set()).add(sym_type)
    return syms


def _link_exe(objs: list[Path], out: Path) -> subprocess.CompletedProcess[str]:
    cmd = ["clang", "-fuse-ld=lld", *[str(o) for o in objs], "-o", str(out)]
    return subprocess.run(cmd, capture_output=True, text=True)


@unittest.skipUnless(_have_toolchain(), "clang, llvm-nm, and ld.lld are required")
class ArchIrqLinkContractTests(unittest.TestCase):
    def test_neutral_intr_has_no_x86_vector_table(self) -> None:
        self.assertFalse((REPO_ROOT / "kernel" / "intr" / "vector_dispatch.c").exists())
        self.assertFalse((REPO_ROOT / "kernel" / "include" / "intr" / "vector_dispatch.h").exists())
        x86_vd = REPO_ROOT / "kernel" / "arch" / "x86_64" / "intr" / "vector_dispatch.c"
        self.assertTrue(x86_vd.is_file())

        forbidden = {
            "intr_handler_table",
            "intr_handler_param",
            "intr_dispatch_registered_vector",
        }
        with tempfile.TemporaryDirectory() as tmp:
            tmp_dir = Path(tmp)
            neutral_sources = sorted((REPO_ROOT / "kernel" / "intr").glob("*.c"))
            self.assertTrue(neutral_sources)
            for src in neutral_sources:
                obj = tmp_dir / f"{src.stem}.o"
                _compile_obj(src, obj)
                syms = _nm_symbols(obj)
                leaked = forbidden.intersection(syms.keys())
                self.assertEqual(
                    leaked,
                    set(),
                    f"unexpected x86 vector symbols in {src.name}: {sorted(leaked)}",
                )

            x86_obj = tmp_dir / "x86_vector_dispatch.o"
            _compile_obj(x86_vd, x86_obj)
            x86_syms = _nm_symbols(x86_obj)
            self.assertIn("T", x86_syms.get("x86_handle_registered_irq", set()))
            self.assertIn("intr_handler_table", x86_syms)
            self.assertIn("intr_handler_param", x86_syms)
            self.assertNotIn("intr_dispatch_registered_vector", x86_syms)

    def test_arch_irq_hooks_symbol_contract(self) -> None:
        hooks_src = REPO_ROOT / "kernel" / "intr" / "arch_irq_hooks.c"
        with tempfile.TemporaryDirectory() as tmp:
            obj = Path(tmp) / "arch_irq_hooks.o"
            _compile_obj(hooks_src, obj)
            syms = _nm_symbols(obj)

        for mandatory in ("arch_irq_select_controller", "arch_irq_dispatch"):
            self.assertNotIn(
                mandatory,
                syms,
                f"mandatory contract {mandatory} must not have a weak stub in arch_irq_hooks.c",
            )

        for optional in (
            "arch_irq_gsi_to_vector",
            "arch_irq_vector_to_gsi",
            "arch_irq_isa_to_gsi",
            "arch_irq_route_prepare",
            "arch_irq_register_gsi",
            "arch_irq_unregister_gsi",
        ):
            self.assertEqual(
                syms.get(optional),
                {"W"},
                f"optional default {optional} must be a weak definition (W)",
            )

    def test_missing_select_controller_fails_link_and_strong_backend_succeeds(self) -> None:
        irq_src = REPO_ROOT / "kernel" / "intr" / "irq.c"
        hooks_src = REPO_ROOT / "kernel" / "intr" / "arch_irq_hooks.c"

        stub_c = """
#include <stddef.h>
#include <stdint.h>
#include <intr/interrupt.h>

void *kmalloc(size_t sz) { (void)sz; return NULL; }
void kfree(void *p) { (void)p; }
void arch_irq_install(void) {}
void softirq_init(void) {}

static void dummy_handler(uint64_t nr, uint64_t param, pt_regs_t *regs) {
    (void)nr; (void)param; (void)regs;
}

int main(void) {
    return register_irq(1, NULL, dummy_handler, 0, 0, "probe");
}
"""
        backend_c = """
#include <stddef.h>
#include <stdint.h>
#include <arch/irq.h>

hw_int_controller_t *arch_irq_select_controller(uint32_t gsi) {
    (void)gsi;
    return NULL;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            tmp_dir = Path(tmp)
            irq_obj = tmp_dir / "irq.o"
            hooks_obj = tmp_dir / "arch_irq_hooks.o"
            stub_src = tmp_dir / "stub.c"
            stub_obj = tmp_dir / "stub.o"
            backend_src = tmp_dir / "backend.c"
            backend_obj = tmp_dir / "backend.o"

            stub_src.write_text(stub_c)
            backend_src.write_text(backend_c)

            _compile_obj(irq_src, irq_obj)
            _compile_obj(hooks_src, hooks_obj)
            _compile_obj(stub_src, stub_obj)
            _compile_obj(backend_src, backend_obj)

            neg = _link_exe([irq_obj, hooks_obj, stub_obj], tmp_dir / "neg.elf")
            self.assertNotEqual(neg.returncode, 0, "linking without arch_irq_select_controller must fail")
            self.assertIn("arch_irq_select_controller", neg.stderr)

            pos = _link_exe([irq_obj, hooks_obj, stub_obj, backend_obj], tmp_dir / "pos.elf")
            self.assertEqual(
                pos.returncode,
                0,
                f"linking with strong arch_irq_select_controller must succeed:\n{pos.stderr}",
            )

    def test_missing_arch_irq_dispatch_fails_link_and_strong_backend_succeeds(self) -> None:
        hooks_src = REPO_ROOT / "kernel" / "intr" / "arch_irq_hooks.c"

        caller_c = """
#include <stddef.h>
#include <arch/irq.h>

int main(void) {
    arch_irq_dispatch(NULL, 0);
    return 0;
}
"""
        backend_c = """
#include <arch/irq.h>

void arch_irq_dispatch(pt_regs_t *regs, uint64_t hwirq) {
    (void)regs; (void)hwirq;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            tmp_dir = Path(tmp)
            hooks_obj = tmp_dir / "arch_irq_hooks.o"
            caller_src = tmp_dir / "caller.c"
            caller_obj = tmp_dir / "caller.o"
            backend_src = tmp_dir / "backend.c"
            backend_obj = tmp_dir / "backend.o"

            caller_src.write_text(caller_c)
            backend_src.write_text(backend_c)

            _compile_obj(hooks_src, hooks_obj)
            _compile_obj(caller_src, caller_obj)
            _compile_obj(backend_src, backend_obj)

            neg = _link_exe([hooks_obj, caller_obj], tmp_dir / "neg.elf")
            self.assertNotEqual(neg.returncode, 0, "linking without arch_irq_dispatch must fail")
            self.assertIn("arch_irq_dispatch", neg.stderr)

            pos = _link_exe([hooks_obj, caller_obj, backend_obj], tmp_dir / "pos.elf")
            self.assertEqual(
                pos.returncode,
                0,
                f"linking with strong arch_irq_dispatch must succeed:\n{pos.stderr}",
            )


if __name__ == "__main__":
    unittest.main()
