"""Consolidated build flag, header boundary, link rule, disk inspect, and published image tests."""

from __future__ import annotations

TEST_MANIFEST = {
    "id": "qemutests.test_build_contract_suite",
    "layer": "harness",
    "subsystem": "intr",
    "scenarios": [
        "test_framework.build_contract.unit"
    ],
    "tier": "pr"
}


# ==========================================================================
# Merged from qemutests/test_arch_irq_link_contract.py
# ==========================================================================

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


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


# ==========================================================================
# Merged from qemutests/test_build_flag_names.py
# ==========================================================================

import json
import re
import unittest
from pathlib import Path

_build_flag_names__ROOT = Path(__file__).resolve().parents[1]


# `NAME=` / `NAME =` on a make command line.
FLAG_RE = re.compile(r"\b([A-Z][A-Z0-9_]*)\s*=")
# Any upper-case identifier the build system mentions.
IDENT_RE = re.compile(r"\b[A-Z][A-Z0-9_]*\b")

WORKFLOW = _build_flag_names__ROOT / ".github" / "workflows" / "ci.yml"


def _build_sources() -> list[Path]:
    """The make build system: the root Makefile, every mk/*.mk fragment
    and the component Makefiles.  Submodules (thirdpart/) and generated
    trees (build/) are excluded — they are not the build system's
    vocabulary."""
    files = [_build_flag_names__ROOT / "Makefile"]
    files += sorted((_build_flag_names__ROOT / "mk").rglob("*.mk"))
    for component in ("kernel", "libc", "user", "hosttests", "boot"):
        files += sorted((_build_flag_names__ROOT / component).rglob("Makefile"))
    return [path for path in files if path.is_file()]


def _known_names() -> set[str]:
    names: set[str] = set()
    for path in _build_sources():
        text = path.read_text(encoding="utf-8", errors="replace")
        names.update(IDENT_RE.findall(text))
    return names


def _suite_entrypoints() -> list[tuple[str, str]]:
    data = json.loads((_build_flag_names__ROOT / "config" / "test-catalog.json").read_text(encoding="utf-8"))
    out: list[tuple[str, str]] = []
    for entry in data.get("entries", []):
        if entry.get("kind") != "suite":
            continue
        eid = entry["id"]
        if entry.get("entrypoint"):
            out.append((eid, entry["entrypoint"]))
        if entry.get("flavor"):
            out.append((eid, entry["flavor"]))
    return out


def _workflow_make_lines() -> list[str]:
    lines = []
    for raw in WORKFLOW.read_text(encoding="utf-8").splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        if "make " in line:
            lines.append(line)
    return lines


class BuildFlagNameTests(unittest.TestCase):
    def _assert_flags_known(self, source: str, command: str, known: set[str]) -> None:
        unknown = sorted(set(FLAG_RE.findall(command)) - known)
        self.assertEqual(
            unknown,
            [],
            f"{source} sets build flag(s) the build system does not know: "
            f"{', '.join(unknown)} — the build would ignore them",
        )

    def test_suite_entrypoint_flags_exist_in_build_system(self):
        known = _known_names()
        for suite_id, entrypoint in _suite_entrypoints():
            with self.subTest(suite=suite_id):
                self._assert_flags_known(f"suite {suite_id} entrypoint", entrypoint, known)

    def test_workflow_make_flags_exist_in_build_system(self):
        known = _known_names()
        for line in _workflow_make_lines():
            with self.subTest(line=line):
                self._assert_flags_known("ci.yml", line, known)


# ==========================================================================
# Merged from qemutests/test_context_facade.py
# ==========================================================================

from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest


_context_facade__ROOT = Path(__file__).resolve().parents[1]
INCLUDE_DIR = _context_facade__ROOT / "kernel" / "include"


def _strip_c_comments(text: str) -> str:
    pattern = re.compile(r"//[^\n]*|/\*.*?\*/", re.DOTALL)
    return pattern.sub("", text)


def _extract_c_function(source: str, func_name: str) -> str:
    clean = _strip_c_comments(source)
    match = re.search(rf"\b{re.escape(func_name)}\s*\([^;{{}}]*\)\s*\{{", clean)
    if not match:
        raise AssertionError(f"Could not find definition of {func_name}")
    start = match.start()
    brace_start = clean.index("{", match.start())
    depth = 0
    for idx in range(brace_start, len(clean)):
        ch = clean[idx]
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                return clean[start : idx + 1]
    raise AssertionError(f"Unbalanced braces in {func_name}")


class ContextFacadeTests(unittest.TestCase):
    def setUp(self) -> None:
        self.clang = shutil.which("clang")
        if not self.clang:
            self.skipTest("clang is not available in PATH")

    def _run_clang(
        self,
        target: str,
        source: str,
        extra_flags: list[str] | None = None,
    ) -> subprocess.CompletedProcess[str]:
        cmd = [
            self.clang,
            "-target",
            target,
            f"-I{INCLUDE_DIR}",
            "-ffreestanding",
            "-Werror",
            "-fsyntax-only",
        ]
        if extra_flags:
            cmd.extend(extra_flags)
        cmd.extend(["-x", "c", "-"])
        return subprocess.run(
            cmd,
            input=source,
            text=True,
            capture_output=True,
        )

    def test_prepare_hook_header(self) -> None:
        src = """
        #include <arch/context.h>

        static void (*const prepare_hook_probe)(task_t *, struct pt_regs *) =
            arch_task_prepare_user_entry;

        int context_facade_probe(void) {
            return prepare_hook_probe != 0;
        }
        """
        for target in ("x86_64-unknown-none", "aarch64-none-elf"):
            with self.subTest(target=target):
                res = self._run_clang(target, src)
                self.assertEqual(
                    res.returncode,
                    0,
                    f"{target} <arch/context.h> probe failed:\n"
                    f"stdout: {res.stdout}\nstderr: {res.stderr}",
                )

    def test_production_prepare_callers(self) -> None:
        task_h = (_context_facade__ROOT / "kernel" / "include" / "sched" / "task.h").read_text(
            encoding="utf-8"
        )
        self.assertNotIn(
            "ret_from_intr",
            _strip_c_comments(task_h),
            "kernel/include/sched/task.h must no longer declare ret_from_intr",
        )

        exec_src = (_context_facade__ROOT / "kernel" / "arch" / "x86_64" / "sched" / "exec.c").read_text(
            encoding="utf-8"
        )
        spawn_common_fn = _extract_c_function(exec_src, "x86_spawn_user_task_common")
        spawn_call_idx = spawn_common_fn.find("arch_task_prepare_user_entry(")
        self.assertNotEqual(
            spawn_call_idx,
            -1,
            "x86_spawn_user_task_common must call arch_task_prepare_user_entry",
        )
        spawn_rdx_idx = spawn_common_fn.find("regs->rdx")
        self.assertNotEqual(spawn_rdx_idx, -1)
        self.assertLess(
            spawn_rdx_idx,
            spawn_call_idx,
            "x86_spawn_user_task_common must populate pt_regs before calling arch_task_prepare_user_entry",
        )
        self.assertNotIn("ret_from_intr", spawn_common_fn)
        spawn_fn = _extract_c_function(exec_src, "spawn_user_task")
        self.assertIn("x86_spawn_user_task_common(", spawn_fn)

        fork_src = (_context_facade__ROOT / "kernel" / "arch" / "x86_64" / "sched" / "fork.c").read_text(
            encoding="utf-8"
        )
        fork_fn = _extract_c_function(fork_src, "arch_fork_prepare_child")
        fork_call_idx = fork_fn.find("arch_task_prepare_user_entry(")
        self.assertNotEqual(
            fork_call_idx,
            -1,
            "arch_fork_prepare_child must call arch_task_prepare_user_entry",
        )
        rax_zero_idx = fork_fn.find("child_regs->rax = 0")
        self.assertNotEqual(rax_zero_idx, -1)
        self.assertLess(
            rax_zero_idx,
            fork_call_idx,
            "arch_fork_prepare_child must zero child_regs->rax before calling arch_task_prepare_user_entry",
        )
        self.assertIn("tsk->thread->rsp0", fork_fn)
        self.assertNotIn("ret_from_intr", fork_fn)

        user_task_src = (
            _context_facade__ROOT / "kernel" / "arch" / "aarch64" / "cpu" / "user_task.c"
        ).read_text(encoding="utf-8")
        prepare_fn = _extract_c_function(user_task_src, "user_task_prepare")
        prepare_call_idx = prepare_fn.find("arch_task_prepare_user_entry(")
        self.assertNotEqual(
            prepare_call_idx,
            -1,
            "user_task_prepare must call arch_task_prepare_user_entry",
        )
        x0_zero_idx = prepare_fn.find("->x0 = 0")
        init_regs_idx = prepare_fn.find("aarch64_user_image_init_regs(")
        self.assertNotEqual(x0_zero_idx, -1)
        self.assertNotEqual(init_regs_idx, -1)
        self.assertLess(
            x0_zero_idx,
            prepare_call_idx,
            "user_task_prepare must zero child frame x0 before calling arch_task_prepare_user_entry",
        )
        self.assertLess(
            init_regs_idx,
            prepare_call_idx,
            "user_task_prepare must initialize fresh-image regs before calling arch_task_prepare_user_entry",
        )

    def test_restore_symbol_assembler_only(self) -> None:
        asm_src = """
        #include <arch/context.h>
        .globl ARCH_CONTEXT_RESTORE_FRAME
        ARCH_CONTEXT_RESTORE_FRAME:
        """
        c_src = """
        #include <arch/context.h>
        #ifdef ARCH_CONTEXT_RESTORE_FRAME
        #error "ARCH_CONTEXT_RESTORE_FRAME must not be defined for C"
        #endif
        int context_facade_asm_macro_absent(void) { return 1; }
        """
        for target in ("x86_64-unknown-none", "aarch64-none-elf"):
            with self.subTest(target=target, mode="asm"):
                cmd = [
                    self.clang,
                    "-target",
                    target,
                    f"-I{INCLUDE_DIR}",
                    "-E",
                    "-P",
                    "-x",
                    "assembler-with-cpp",
                    "-",
                ]
                res = subprocess.run(cmd, input=asm_src, text=True, capture_output=True)
                self.assertEqual(
                    res.returncode,
                    0,
                    f"{target} asm preprocess failed:\n{res.stderr}",
                )
                self.assertIn(".globl arch_context_restore_frame", res.stdout)
                self.assertIn("arch_context_restore_frame:", res.stdout)
                self.assertNotIn("void arch_context_restore_frame", res.stdout)
            with self.subTest(target=target, mode="c"):
                res = self._run_clang(target, c_src)
                self.assertEqual(
                    res.returncode,
                    0,
                    f"{target} C macro guard failed:\n{res.stderr}",
                )

        x86_entry = (
            _context_facade__ROOT / "kernel" / "arch" / "x86_64" / "intr" / "entry.S"
        ).read_text(encoding="utf-8")
        self.assertIn("#include <arch/context.h>", x86_entry)
        self.assertIn(".global ARCH_CONTEXT_RESTORE_FRAME", x86_entry)
        self.assertIn("ARCH_CONTEXT_RESTORE_FRAME:", x86_entry)
        rfi_block = re.search(
            r"ENTRY\(ret_from_intr\).*?ENTRY\(divide_error\)", x86_entry, re.DOTALL
        )
        self.assertIsNotNone(rfi_block)
        assert rfi_block is not None
        self.assertRegex(
            rfi_block.group(0), r"\bjmp\s+ARCH_CONTEXT_RESTORE_FRAME\b"
        )
        ret_exc_block = re.search(
            r"ret_from_exception:.*?ENTRY\(ret_from_intr\)", x86_entry, re.DOTALL
        )
        self.assertIsNotNone(ret_exc_block)
        assert ret_exc_block is not None
        self.assertRegex(ret_exc_block.group(0), r"\bjmp\s+RESTORE_ALL\b")
        self.assertNotIn("ARCH_CONTEXT_RESTORE_FRAME", ret_exc_block.group(0))

        a64_entry = (
            _context_facade__ROOT / "kernel" / "arch" / "aarch64" / "intr" / "entry.S"
        ).read_text(encoding="utf-8")
        self.assertIn("#include <arch/context.h>", a64_entry)
        self.assertRegex(
            a64_entry,
            r"restore_pt_regs:\s*\n\s*\.globl\s+ARCH_CONTEXT_RESTORE_FRAME\s*\n\s*ARCH_CONTEXT_RESTORE_FRAME:"
            r"|\.globl\s+ARCH_CONTEXT_RESTORE_FRAME\s*\nrestore_pt_regs:\s*\nARCH_CONTEXT_RESTORE_FRAME:",
        )
        el0_restore_block = re.search(
            r"aarch64_el0_restore:.*?\.size\s+aarch64_el0_restore", a64_entry, re.DOTALL
        )
        self.assertIsNotNone(el0_restore_block)
        assert el0_restore_block is not None
        self.assertRegex(
            el0_restore_block.group(0),
            r"mov\s+sp,\s*x0\s*\n\s*b\s+ARCH_CONTEXT_RESTORE_FRAME\b",
        )
        el0_irq_block = re.search(
            r"el0_irq_entry:.*?el0_sync_entry:", a64_entry, re.DOTALL
        )
        self.assertIsNotNone(el0_irq_block)
        assert el0_irq_block is not None
        self.assertRegex(
            el0_irq_block.group(0), r"\bb\s+ARCH_CONTEXT_RESTORE_FRAME\b"
        )
        el0_sync_block = re.search(
            r"el0_sync_entry:.*?#if\s+AARCH64_EL0_TEST(.*?)#else", a64_entry, re.DOTALL
        )
        self.assertIsNotNone(el0_sync_block)
        assert el0_sync_block is not None
        self.assertRegex(
            el0_sync_block.group(0), r"\bcbnz\s+w0,\s*ARCH_CONTEXT_RESTORE_FRAME\b"
        )
        self.assertRegex(
            el0_sync_block.group(1), r"\bb\s+restore_pt_regs\b"
        )
        el1_sync_block = re.search(
            r"el1_sync_entry:.*?el0_irq_entry:", a64_entry, re.DOTALL
        )
        self.assertIsNotNone(el1_sync_block)
        assert el1_sync_block is not None
        self.assertRegex(el1_sync_block.group(0), r"\bb\s+restore_pt_regs\b")
        self.assertNotIn("ARCH_CONTEXT_RESTORE_FRAME", el1_sync_block.group(0))

    def test_return_mode_constants(self) -> None:
        asm_src = """
        #include <arch/context.h>
        .long ARCH_CONTEXT_RETURN_FULL
        """
        c_src = """
        #include <arch/context.h>
        _Static_assert(ARCH_CONTEXT_RETURN_FULL == 0,
                       "ARCH_CONTEXT_RETURN_FULL must be 0");
        _Static_assert(CONTEXT_RETURN_FULL == ARCH_CONTEXT_RETURN_FULL,
                       "CONTEXT_RETURN_FULL must match ARCH_CONTEXT_RETURN_FULL");
        _Static_assert(CONTEXT_RETURN_SIGNAL_ONLY == 1,
                       "CONTEXT_RETURN_SIGNAL_ONLY must be 1");
        int return_mode_probe(void) { return CONTEXT_RETURN_FULL; }
        """
        for target in ("x86_64-unknown-none", "aarch64-none-elf"):
            with self.subTest(target=target, mode="asm"):
                cmd = [
                    self.clang,
                    "-target",
                    target,
                    f"-I{INCLUDE_DIR}",
                    "-E",
                    "-P",
                    "-x",
                    "assembler-with-cpp",
                    "-",
                ]
                res = subprocess.run(cmd, input=asm_src, text=True, capture_output=True)
                self.assertEqual(res.returncode, 0, res.stderr)
                self.assertRegex(res.stdout, r"\.long\s+0\b")
            with self.subTest(target=target, mode="c"):
                res = self._run_clang(target, c_src)
                self.assertEqual(res.returncode, 0, res.stderr)


# ==========================================================================
# Merged from qemutests/test_disk_inspect.py
# ==========================================================================

import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

_disk_inspect__ROOT = Path(__file__).resolve().parents[1]
if str(_disk_inspect__ROOT) not in sys.path:
    sys.path.insert(0, str(_disk_inspect__ROOT))

from qemutests.harness.disk_inspect import (
    EXT2_SUPER_MAGIC,
    GPT_SIGNATURE,
    SECTOR_SIZE,
    extract_ext2_partition,
    find_ext2_partition,
    check_ext2_fsck,
    extract_file,
    find_e2fsprogs_tool,
    prepare_scratch_image,
    splice_ext2_partition,
    read_ext2_superblock,
    read_gpt_partitions,
)



def _make_synthetic_gpt_ext2(path: Path) -> None:
    img = bytearray(SECTOR_SIZE * 20)
    # GPT header at LBA 1
    hdr = struct.pack(
        "<8sIIIIQQQQ16sQIII",
        GPT_SIGNATURE,
        0x00010000,
        92,
        0,
        0,
        1,
        19,
        2,
        18,
        b"\x11" * 16,
        2,
        4,
        128,
        0,
    )
    img[SECTOR_SIZE : SECTOR_SIZE + len(hdr)] = hdr
    # Partition 0 starting at LBA 4, ending at LBA 15, named "ROOT"
    name_u16 = "ROOT".encode("utf-16le").ljust(72, b"\x00")
    ent = (b"\x22" * 16) + (b"\x33" * 16) + struct.pack("<QQQ", 4, 15, 0) + name_u16
    img[2 * SECTOR_SIZE : 2 * SECTOR_SIZE + 128] = ent
    # ext2 superblock at partition offset + 1024
    sb_off = 4 * SECTOR_SIZE + 1024
    sb = bytearray(256)
    struct.pack_into("<IIIII", sb, 0, 128, 64, 0, 50, 120)
    struct.pack_into("<I", sb, 24, 0)       # 1024-byte blocks
    struct.pack_into("<I", sb, 40, 128)     # inodes_per_group
    struct.pack_into("<H", sb, 56, EXT2_SUPER_MAGIC)
    struct.pack_into("<I", sb, 76, 1)       # rev 1
    struct.pack_into("<H", sb, 88, 256)     # inode size
    sb[120:128] = b"OS01ROOT"
    img[sb_off : sb_off + 256] = sb
    path.write_bytes(img)


class TestDiskInspect(unittest.TestCase):
    def test_read_gpt_and_ext2(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            img = Path(td) / "disk.img"
            _make_synthetic_gpt_ext2(img)
            parts = read_gpt_partitions(img)
            self.assertEqual(len(parts), 1)
            self.assertEqual(parts[0].name, "ROOT")
            self.assertEqual(parts[0].first_lba, 4)

            sb = read_ext2_superblock(img, parts[0].offset_bytes)
            self.assertEqual(sb.magic, EXT2_SUPER_MAGIC)
            self.assertEqual(sb.block_size, 1024)
            self.assertEqual(sb.inode_size, 256)
            self.assertEqual(sb.volume_name, "OS01ROOT")

            found = find_ext2_partition(img)
            self.assertIsNotNone(found)
            assert found is not None
            self.assertEqual(found[0].name, "ROOT")

    def test_rejects_missing_gpt(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            img = Path(td) / "empty.img"
            img.write_bytes(b"\x00" * 4096)
            with self.assertRaises(ValueError):
                read_gpt_partitions(img)


    def test_extract_and_splice_ext2_partition(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            img = Path(td) / "disk.img"
            _make_synthetic_gpt_ext2(img)
            orig_gpt = img.read_bytes()[: 4 * SECTOR_SIZE]

            part_file = Path(td) / "part.ext2"
            out_path, offset, length = extract_ext2_partition(img, part_file)
            self.assertEqual(out_path, part_file)
            self.assertEqual(offset, 4 * SECTOR_SIZE)
            self.assertEqual(part_file.stat().st_size, length)

            # Mutate the last 8 bytes inside the extracted partition and splice back
            buf = bytearray(part_file.read_bytes())
            buf[-8:] = b"OS01TEST"
            part_file.write_bytes(buf)
            splice_ext2_partition(img, part_file, offset)

            final = img.read_bytes()
            self.assertEqual(final[: 4 * SECTOR_SIZE], orig_gpt)
            end_off = offset + length
            self.assertEqual(final[end_off - 8 : end_off], b"OS01TEST")


    def test_real_ext2_plan_inject_extract_and_fsck(self) -> None:
        try:
            mke2fs = find_e2fsprogs_tool("mke2fs")
            debugfs = find_e2fsprogs_tool("debugfs")
            find_e2fsprogs_tool("e2fsck")
        except FileNotFoundError:
            self.skipTest("e2fsprogs not installed")

        with tempfile.TemporaryDirectory() as td:
            td_p = Path(td)
            # Build a 2 MiB ext2 partition inside a 3 MiB GPT disk
            part_lba = 2048
            part_sectors = 4096  # 2 MiB
            total_sectors = part_lba + part_sectors + 64
            ext2_raw = td_p / "part.ext2"
            ext2_raw.write_bytes(b"\x00" * (part_sectors * SECTOR_SIZE))
            subprocess.run(
                [mke2fs, "-q", "-t", "ext2", "-b", "1024", "-F", str(ext2_raw)],
                check=True,
            )
            subprocess.run(
                [debugfs, "-w", "-R", "mkdir /etc", str(ext2_raw)],
                check=True,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )

            disk = td_p / "base.img"
            buf = bytearray(total_sectors * SECTOR_SIZE)
            hdr = struct.pack(
                "<8sIIIIQQQQ16sQIII",
                GPT_SIGNATURE, 0x00010000, 92, 0, 0,
                1, total_sectors - 1, 34, total_sectors - 34,
                b"\x11" * 16, 2, 4, 128, 0,
            )
            buf[SECTOR_SIZE : SECTOR_SIZE + len(hdr)] = hdr
            name_u16 = "ROOT".encode("utf-16le").ljust(72, b"\x00")
            ent = (b"\x22" * 16) + (b"\x33" * 16) + struct.pack(
                "<QQQ", part_lba, part_lba + part_sectors - 1, 0
            ) + name_u16
            buf[2 * SECTOR_SIZE : 2 * SECTOR_SIZE + 128] = ent
            ext2_bytes = ext2_raw.read_bytes()
            buf[part_lba * SECTOR_SIZE : (part_lba + part_sectors) * SECTOR_SIZE] = ext2_bytes
            disk.write_bytes(buf)

            # 1. Clean fsck passes
            ok, out = check_ext2_fsck(disk)
            self.assertTrue(ok, out)

            # 2. prepare_scratch_image injects /etc/test.plan without touching base
            plan = "suite=unit\nstep id=s1 timeout=5 req=1 cmd=/bin/true\n"
            scratch = prepare_scratch_image(disk, td_p / "run", plan_text=plan)
            ok2, out2 = check_ext2_fsck(scratch)
            self.assertTrue(ok2, out2)

            # 3. extract_file reads back the exact injected plan
            extracted = extract_file(scratch, "/etc/test.plan", td_p / "got.plan")
            self.assertEqual(extracted.read_text(encoding="utf-8"), plan)

            # 4. Corrupting the free-blocks count in the superblock causes fsck failure
            sb_off = part_lba * SECTOR_SIZE + 1024
            raw_s = bytearray(scratch.read_bytes())
            struct.pack_into("<I", raw_s, sb_off + 32, 0)
            scratch.write_bytes(raw_s)
            ok3, _out3 = check_ext2_fsck(scratch)
            self.assertFalse(ok3)


# ==========================================================================
# Merged from qemutests/test_link_rules.py
# ==========================================================================

import json
from pathlib import Path
import re
import sys
import tempfile
import unittest

_link_rules__ROOT = Path(__file__).resolve().parents[1]
_link_rules__TOOLS_TESTS = _link_rules__ROOT / "tools" / "tests"
if str(_link_rules__TOOLS_TESTS) not in sys.path:
    sys.path.insert(0, str(_link_rules__TOOLS_TESTS))

import scan_tests  # noqa: E402



class LinkRuleGenTest(unittest.TestCase):
    def _write_case(self, root: Path, name: str, header: str) -> None:
        cases = root / "hosttests" / "cases"
        cases.mkdir(parents=True, exist_ok=True)
        (cases / f"{name}.c").write_text(
            header + f"\nHOST_CASE({name}, basic, NULL, basic, NULL);\nHOST_CASE_MAIN({name})\n",
            encoding="utf-8",
        )

    def _write_bridge(self, root: Path, entries: list[dict]) -> Path:
        cfg = root / "config"
        cfg.mkdir(parents=True, exist_ok=True)
        bp = cfg / "test-bridge.json"
        bp.write_text(json.dumps({"schema_version": 2, "entries": entries, "ignored": []}), encoding="utf-8")
        return bp

    def test_link_and_mock_generates_explicit_elf_rule(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            self._write_case(
                root,
                "test_alpha",
                "/* @os01-test\n"
                " * id: test_alpha\n"
                " * layer: host\n"
                " * subsystem: fs\n"
                " * timing: strict\n"
                " * tier: pr\n"
                " * link: fs-prod\n"
                " * mock: mm-brk\n"
                " * isolation: fork\n"
                " * scenarios: []\n"
                " */",
            )
            bp = self._write_bridge(root, [])
            scan_tests.emit(str(root), str(bp), str(root))
            rules_path = root / "mk" / "generated" / "test-link-rules.mk"
            self.assertTrue(rules_path.is_file(), "test-link-rules.mk must be emitted")
            text = rules_path.read_text(encoding="utf-8")
            self.assertIn("$(TEST_BLD)/test_alpha.elf:", text)
            self.assertIn("$(LINK_GROUP_fs-prod)", text)
            self.assertIn("$(MOCK_PROFILE_mm-brk)", text)
            self.assertIn("-DTEST_ISOLATION_FORK=1", text)

    def test_host_without_link_or_fork_generates_no_elf_rule(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            self._write_case(
                root,
                "test_manual",
                "/* @os01-test\n"
                " * id: test_manual\n"
                " * layer: host\n"
                " * subsystem: memory\n"
                " * timing: strict\n"
                " * tier: nightly\n"
                " * mock: mm-brk\n"
                " * isolation: none\n"
                " * scenarios: []\n"
                " */",
            )
            bp = self._write_bridge(
                root,
                [
                    {
                        "kind": "host_test",
                        "id": "test_bridge_only",
                        "layer": "host",
                        "subsystem": "fs",
                        "timing": "strict",
                        "tier": "nightly",
                        "isolation": "none",
                        "scenarios": [],
                        "acceptance": "protocol-or-legacy",
                        "source": "hosttests/cases/test_bridge_only.c",
                    }
                ],
            )
            scan_tests.emit(str(root), str(bp), str(root))
            text = (root / "mk" / "generated" / "test-link-rules.mk").read_text(encoding="utf-8")
            self.assertNotIn("test_manual.elf", text)
            self.assertNotIn("test_bridge_only.elf", text)

    def test_isolation_fork_alone_generates_fork_flag_and_rule(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            self._write_case(
                root,
                "test_fork_only",
                "/* @os01-test\n"
                " * id: test_fork_only\n"
                " * layer: host\n"
                " * subsystem: framework\n"
                " * timing: strict\n"
                " * tier: pr\n"
                " * isolation: fork\n"
                " * scenarios: []\n"
                " */",
            )
            bp = self._write_bridge(root, [])
            scan_tests.emit(str(root), str(bp), str(root))
            text = (root / "mk" / "generated" / "test-link-rules.mk").read_text(encoding="utf-8")
            self.assertIn("$(TEST_BLD)/test_fork_only.o:", text)
            self.assertIn("-DTEST_ISOLATION_FORK=1", text)
            self.assertIn("$(TEST_BLD)/test_fork_only.elf: $(TEST_BLD)/test_fork_only.o", text)

    def test_ext2_bmap_link_objects_match_fs_mk_group(self) -> None:
        rules_path = _link_rules__ROOT / "mk" / "generated" / "test-link-rules.mk"
        self.assertTrue(rules_path.is_file(), "mk/generated/test-link-rules.mk missing")
        rules_text = rules_path.read_text(encoding="utf-8")
        self.assertIn("$(TEST_BLD)/test_ext2_bmap.elf: $(TEST_BLD)/test_ext2_bmap.o $(LINK_GROUP_fs-prod)", rules_text)

        fs_mk = (_link_rules__ROOT / "hosttests" / "mk" / "fs.mk").read_text(encoding="utf-8")
        m = re.search(r"LINK_GROUP_fs-prod\s*:?=\s*(.*?)(?:\n\S|\Z)", fs_mk, re.DOTALL)
        self.assertIsNotNone(m, "LINK_GROUP_fs-prod not defined in hosttests/mk/fs.mk")
        group_body = m.group(1)
        expected_objs = {
            "$(TEST_BLD)/vfs_production.o",
            "$(TEST_BLD)/dcache_production.o",
            "$(TEST_BLD)/ext2_production.o",
            "$(TEST_BLD)/serial_sink_stub.o",
            "$(TEST_BLD)/rwlock.o",
            "$(LIBC_OBJS)",
            "$(MOCK_OBJS)",
        }
        tokens = set(re.findall(r"\$\([^)]+\)(?:/[^\s\\]+)?", group_body))
        self.assertEqual(expected_objs, tokens)


# ==========================================================================
# Merged from qemutests/test_mm_header_boundary.py
# ==========================================================================

import json
import subprocess
import tempfile
import unittest
from pathlib import Path

WORKTREE_ROOT = Path(__file__).resolve().parents[1]
SCRIPT = WORKTREE_ROOT / "qemutests" / "mm_header_boundary.py"

# A stub compiler: appends one JSON line per invocation —
#   {"cwd": <cwd>, "argv": [...]}
# — to the file named by $MMHB_STUB_LOG, then exits with
# $MMHB_STUB_RC (default 0) so the positive probes compile.
STUB_COMPILER = r"""
import json, os, subprocess, sys

with open(os.environ["MMHB_STUB_LOG"], "a", encoding="utf-8") as log:
    log.write(json.dumps({
        "cwd": os.getcwd(),
        "argv": sys.argv[1:],
    }) + "\n")
sys.exit(int(os.environ.get("MMHB_STUB_RC", "0")))
"""


def run_audit(*, root: Path, tmp: Path, cmd: list[str]):
    """Run the boundary audit with a stub compiler command after --.

    Returns (proc, calls): the audit process and one parsed JSON line
    per compiler invocation (cwd + argv)."""
    stub = tmp / "stub_compiler.py"
    stub.write_text(STUB_COMPILER, encoding="utf-8")
    log = tmp / "compiler_calls.jsonl"
    if log.exists():
        log.unlink()
    env = {
        "PATH": "/usr/bin:/bin",
        "MMHB_STUB_LOG": str(log),
    }
    proc = subprocess.run(
        ["python3", str(SCRIPT),
         "--arch", "x86_64",
         "--out-dir", str(tmp / "out"),
         "--repo-root", str(root),
         "--", "python3", str(stub), *cmd],
        cwd=str(root / "kernel") if (root / "kernel").is_dir() else str(root),
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=60,
    )
    calls = []
    if log.exists():
        for line in log.read_text(encoding="utf-8").splitlines():
            if line.strip():
                calls.append(json.loads(line))
    return proc, calls


class FlagPlumbingTests(unittest.TestCase):
    """The compiler command after ``--`` reaches the compiler verbatim
    and in order — including multi-token compilers and option-lookalike
    flags (EFFECTIVE_CC is `clang --target=... -ffreestanding ...`)."""

    def test_multitoken_command_and_lookalikes_pass_verbatim(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            cmd = [
                "clang", "--target=x86_64-unknown-none",
                "-ffreestanding", "-fno-builtin",
                "-Iinclude", "-DFOO=1",
                "plain-word", "relative/path.h",
                "--arch", "--comp",   # option-lookalikes must NOT be eaten
            ]
            proc, calls = run_audit(
                root=WORKTREE_ROOT, tmp=tmp, cmd=cmd)
            self.assertGreater(len(calls), 0, proc.stdout)
            for call in calls:
                # The audit appends its own `-c <tu> -o <obj>` suffix;
                # the caller's command must be the verbatim prefix.
                self.assertEqual(
                    cmd, call["argv"][:len(cmd)],
                    f"command mutated: {call['argv']}")

    def test_legacy_cc_flags_option_is_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            proc = subprocess.run(
                ["python3", str(SCRIPT),
                 "--arch", "x86_64",
                 "--out-dir", str(tmp / "out"),
                 "--cc-flags", "-Iinclude",
                 "--", "clang"],
                cwd=str(WORKTREE_ROOT / "kernel"),
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                timeout=60,
            )
            self.assertNotEqual(
                proc.returncode, 0,
                "the removed --cc-flags/--compiler options must be "
                "rejected loudly")

    def test_probe_tus_still_compile_with_real_flags(self) -> None:
        """The audit still PASSES against the real worktree kernel
        flags (positive probes compile, forbidden-name probes fail to
        define, undeclared-symbol probes fail to compile)."""
        proc = subprocess.run(
            ["make", "PROFILE=x86_64-clang", "test-static",
             "CASE=mm-header-boundary"],
            cwd=str(WORKTREE_ROOT),
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            timeout=300,
        )
        self.assertEqual(
            proc.returncode, 0,
            "mm-header-boundary failed against the real configuration:\n"
            + proc.stdout.decode(errors="replace")[-2000:])


# ==========================================================================
# Merged from qemutests/test_retired_build_flags.py
# ==========================================================================

import re
import unittest
from pathlib import Path

_retired_build_flags__ROOT = Path(__file__).resolve().parents[1]


# Single-fault compile-time macros that have been retired in favor of
# KTEST_FAILPOINT() + opt/os01/test runtime configuration.
RETIRED_MACROS: tuple[str, ...] = (
    "AARCH64_M1_TEST",
    "AARCH64_M1_SPARSE",
    "AARCH64_EARLY_ARENA_EXHAUST",
    "AARCH64_M1_TABLE_EXHAUST",
    "AARCH64_M1_AP_BAD_ROOT",
    "BOOT_CONTRACT_CASE_REVERSE",
    "BOOT_CONTRACT_CASE_MISSING",
    "BOOT_CONTRACT_CASE_CYCLE",
    "X86_BOOT_IRQ_TIME_RTC_TIMEOUT",
    "X86_BOOT_IRQ_TIME_FORCE_RTC",
    "X86_BOOT_IRQ_TIME_BSP_LAPIC_FAIL",
    "X86_BOOT_IRQ_TIME_UNSAFE_OPEN",
    "X86_SMP_BOOT_TEST_DELAY_ONLINE",
    "X86_SMP_BOOT_TEST_NO_ONLINE",
    "X86_SMP_BOOT_TEST_NO_SCHEDULER",
    "AARCH64_SYNC_FAULT_TEST",
    "AARCH64_SMP_TEST_NO_ACK_CPU",
    "AARCH64_SCHED_FAULT_SP_TOP",
    "AARCH64_SCHED_FAULT_SP_LOW",
    "AARCH64_SCHED_FAULT_PC_LOW",
    "AARCH64_SCHED_FAULT_PC_DATA",
    "AARCH64_EXCEPTION_TRACE_TEST",
    "AARCH64_EXCEPTION_TRACE_READ",
    "AARCH64_EXCEPTION_TRACE_BAD_FP",
    "AARCH64_EXCEPTION_TRACE_TASK",
    "AARCH64_SERROR_TEST",
    "AARCH64_SERROR_TEST_ORIGIN_EL1T",
    "AARCH64_SERROR_TEST_ORIGIN_EL1H",
    "AARCH64_SERROR_TEST_ORIGIN_EL0T",
    "X86_INTR_FAULT_TEST_BP",
    "X86_INTR_FAULT_TEST_NMI",
    "X86_INTR_FAULT_TEST_TRACE_READ",
    "X86_INTR_FAULT_TEST_TRACE_BAD_FP",
    "BOOT_SERVICES_TEST_OVERLAP",
    "DRIVER_MODEL_FAULT_NAME",
    "TERM_PRESENT_TEST",
    "ARCH6_FSSTRESS_TEST",
)

GUARD_BLOCK_RE = re.compile(
    r"#\s*BEGIN\s+RETIRED_FLAGS_GUARD.*?#\s*END\s+RETIRED_FLAGS_GUARD",
    re.DOTALL,
)


def _scan_files() -> list[Path]:
    files: list[Path] = [_retired_build_flags__ROOT / "Makefile"]
    files.extend(sorted((_retired_build_flags__ROOT / "mk").rglob("*.mk")))
    files.extend(sorted((_retired_build_flags__ROOT / "config").rglob("*.mk")))
    files.extend(sorted((_retired_build_flags__ROOT / "kernel").rglob("*.c")))
    files.extend(sorted((_retired_build_flags__ROOT / "kernel").rglob("*.h")))
    files.append(_retired_build_flags__ROOT / "kernel" / "Makefile")
    files.append(_retired_build_flags__ROOT / "qemutests" / "suites.py")
    files.append(_retired_build_flags__ROOT / ".github" / "workflows" / "ci.yml")
    return [p for p in files if p.is_file()]


def _strip_guard_blocks(text: str) -> str:
    return GUARD_BLOCK_RE.sub("", text)


class RetiredBuildFlagsTests(unittest.TestCase):
    def test_retired_macros_do_not_reappear(self) -> None:
        if not RETIRED_MACROS:
            return
        pat = re.compile(r"\b(" + "|".join(re.escape(m) for m in RETIRED_MACROS) + r")\b")
        hits: list[str] = []
        for path in _scan_files():
            text = _strip_guard_blocks(path.read_text(encoding="utf-8", errors="replace"))
            for lineno, line in enumerate(text.splitlines(), 1):
                m = pat.search(line)
                if m:
                    rel = path.relative_to(_retired_build_flags__ROOT).as_posix()
                    hits.append(f"{rel}:{lineno}: retired macro {m.group(1)}")
        self.assertEqual(
            hits,
            [],
            "Retired single-fault macros reappeared:\n" + "\n".join(hits),
        )


# ==========================================================================
# Merged from qemutests/test_verify_published_image.py
# ==========================================================================

from pathlib import Path
import sys
import unittest

_verify_published_image__ROOT = Path(__file__).resolve().parents[1]
_verify_published_image__TOOLS_TESTS = _verify_published_image__ROOT / "tools" / "tests"
if str(_verify_published_image__TOOLS_TESTS) not in sys.path:
    sys.path.insert(0, str(_verify_published_image__TOOLS_TESTS))



def _facts(**overrides):
    """A complete publish chain; individual tests break exactly one fact."""
    import verify_published_image as vpi

    base = {
        "sha_ref": "ghcr.io/aagu/os01-ci:abc123",
        "latest_ref": "ghcr.io/aagu/os01-ci:latest",
        "version_ref": "ghcr.io/aagu/os01-ci:llvm22.1.8-qemu11.1.1",
        "verified_image": "os01-ci:verify",
        "verified_image_id": "sha256:aaaa",
        "published_image_id": "sha256:aaaa",
        "sha_digest": "sha256:1111",
        "latest_digest": "sha256:1111",
        "version_digest": "sha256:1111",
        "version_published_now": True,
    }
    base.update(overrides)
    return vpi.ImageFacts(**base)


class _FakeDocker:
    """A Docker stand-in that answers from a table."""

    def __init__(self, image_ids=None, digests=None):
        self.image_ids = dict(image_ids or {})
        self.digests = dict(digests or {})
        self.calls: list[tuple[str, str]] = []

    def image_id(self, ref: str) -> str | None:
        self.calls.append(("image_id", ref))
        return self.image_ids.get(ref)

    def registry_digest(self, ref: str) -> str | None:
        self.calls.append(("registry_digest", ref))
        return self.digests.get(ref)


class PublishChainTests(unittest.TestCase):
    """The pure verdict: which facts make the publish chain incomplete."""

    def test_a_complete_chain_reports_nothing(self) -> None:
        import verify_published_image as vpi

        self.assertEqual(vpi.verify(_facts()), [])

    def test_the_verified_image_must_still_exist_locally(self) -> None:
        import verify_published_image as vpi

        errors = vpi.verify(_facts(verified_image_id=None))
        self.assertTrue(any("verified image" in error for error in errors), errors)

    def test_the_published_image_must_exist_locally(self) -> None:
        import verify_published_image as vpi

        errors = vpi.verify(_facts(published_image_id=None))
        self.assertTrue(any("published image" in error for error in errors), errors)

    def test_the_published_image_must_be_the_verified_one(self) -> None:
        import verify_published_image as vpi

        errors = vpi.verify(_facts(published_image_id="sha256:bbbb"))
        self.assertTrue(
            any("is not the image that was verified" in error for error in errors), errors
        )

    def test_the_per_commit_tag_must_be_published(self) -> None:
        import verify_published_image as vpi

        errors = vpi.verify(_facts(sha_digest=None))
        self.assertTrue(any("per-commit tag" in error for error in errors), errors)

    def test_the_latest_tag_must_be_published(self) -> None:
        import verify_published_image as vpi

        errors = vpi.verify(_facts(latest_digest=None))
        self.assertTrue(any("latest tag" in error for error in errors), errors)

    def test_the_latest_tag_must_point_at_the_published_image(self) -> None:
        import verify_published_image as vpi

        errors = vpi.verify(_facts(latest_digest="sha256:2222"))
        self.assertTrue(
            any("latest tag points at" in error for error in errors), errors
        )

    def test_the_version_tag_must_be_published(self) -> None:
        import verify_published_image as vpi

        errors = vpi.verify(_facts(version_digest=None))
        self.assertTrue(any("version tag" in error for error in errors), errors)

    def test_a_version_tag_published_now_must_match_the_published_image(self) -> None:
        import verify_published_image as vpi

        errors = vpi.verify(
            _facts(version_digest="sha256:3333", version_published_now=True)
        )
        self.assertTrue(
            any("version tag was published as" in error for error in errors), errors
        )

    def test_an_older_version_tag_may_point_at_an_earlier_verified_build(self) -> None:
        """An immutable version tag keeps the FIRST verified image of a pin
        set; a later build must not be expected to match it."""
        import verify_published_image as vpi

        errors = vpi.verify(
            _facts(version_digest="sha256:3333", version_published_now=False)
        )
        self.assertEqual(errors, [])


class GatherTests(unittest.TestCase):
    """The facts are read from the local daemon and from the registry."""

    def test_gather_reads_both_ends_of_the_chain(self) -> None:
        import verify_published_image as vpi

        docker = _FakeDocker(
            image_ids={
                "os01-ci:verify": "sha256:aaaa",
                "ghcr.io/aagu/os01-ci:abc123": "sha256:aaaa",
            },
            digests={
                "ghcr.io/aagu/os01-ci:abc123": "sha256:1111",
                "ghcr.io/aagu/os01-ci:latest": "sha256:1111",
                "ghcr.io/aagu/os01-ci:llvm22.1.8-qemu11.1.1": "sha256:1111",
            },
        )
        facts = vpi.gather(
            docker,
            sha_ref="ghcr.io/aagu/os01-ci:abc123",
            latest_ref="ghcr.io/aagu/os01-ci:latest",
            version_ref="ghcr.io/aagu/os01-ci:llvm22.1.8-qemu11.1.1",
            verified_image="os01-ci:verify",
            version_published_now=True,
        )
        self.assertEqual(vpi.verify(facts), [])
        self.assertEqual(facts.verified_image_id, "sha256:aaaa")
        self.assertEqual(facts.sha_digest, "sha256:1111")
        self.assertIn(
            ("registry_digest", "ghcr.io/aagu/os01-ci:latest"), docker.calls
        )

    def test_a_missing_registry_entry_is_reported_as_a_missing_digest(self) -> None:
        import verify_published_image as vpi

        docker = _FakeDocker(
            image_ids={
                "os01-ci:verify": "sha256:aaaa",
                "ghcr.io/aagu/os01-ci:abc123": "sha256:aaaa",
            },
            digests={"ghcr.io/aagu/os01-ci:abc123": "sha256:1111"},
        )
        facts = vpi.gather(
            docker,
            sha_ref="ghcr.io/aagu/os01-ci:abc123",
            latest_ref="ghcr.io/aagu/os01-ci:latest",
            version_ref="ghcr.io/aagu/os01-ci:llvm22.1.8-qemu11.1.1",
            verified_image="os01-ci:verify",
            version_published_now=False,
        )
        self.assertIsNone(facts.latest_digest)
        self.assertTrue(vpi.verify(facts))


class CliTests(unittest.TestCase):
    """The tool is a gate: it must fail the job when the chain is broken."""

    def test_the_cli_exits_zero_on_a_complete_chain(self) -> None:
        import verify_published_image as vpi

        code = vpi.main(
            [
                "--sha-ref",
                "ghcr.io/aagu/os01-ci:abc123",
                "--latest-ref",
                "ghcr.io/aagu/os01-ci:latest",
                "--version-ref",
                "ghcr.io/aagu/os01-ci:llvm22.1.8-qemu11.1.1",
                "--verified-image",
                "os01-ci:verify",
            ],
            docker=_FakeDocker(
                image_ids={
                    "os01-ci:verify": "sha256:aaaa",
                    "ghcr.io/aagu/os01-ci:abc123": "sha256:aaaa",
                },
                digests={
                    "ghcr.io/aagu/os01-ci:abc123": "sha256:1111",
                    "ghcr.io/aagu/os01-ci:latest": "sha256:1111",
                    "ghcr.io/aagu/os01-ci:llvm22.1.8-qemu11.1.1": "sha256:1111",
                },
            ),
        )
        self.assertEqual(code, 0)

    def test_the_cli_exits_non_zero_on_a_broken_chain(self) -> None:
        import verify_published_image as vpi

        code = vpi.main(
            [
                "--sha-ref",
                "ghcr.io/aagu/os01-ci:abc123",
                "--latest-ref",
                "ghcr.io/aagu/os01-ci:latest",
                "--version-ref",
                "ghcr.io/aagu/os01-ci:llvm22.1.8-qemu11.1.1",
                "--verified-image",
                "os01-ci:verify",
            ],
            docker=_FakeDocker(
                image_ids={
                    "os01-ci:verify": "sha256:aaaa",
                    "ghcr.io/aagu/os01-ci:abc123": "sha256:bbbb",
                },
                digests={
                    "ghcr.io/aagu/os01-ci:abc123": "sha256:1111",
                    "ghcr.io/aagu/os01-ci:latest": "sha256:2222",
                    "ghcr.io/aagu/os01-ci:llvm22.1.8-qemu11.1.1": "sha256:1111",
                },
            ),
        )
        self.assertEqual(code, 1)


if __name__ == "__main__":
    import unittest
    unittest.main()
