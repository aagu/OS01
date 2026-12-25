#!/usr/bin/env python3
"""Fixtures for the complete native interrupt wiring audit.

The audit proves, from the **production ELF** symbol table and real
instruction dataflow, the installed native dispatch wiring:

    x86:      stub → thin C entry → arch_intr_dispatch → x86 backend
    aarch64:  vector slot → el1_sync_entry → aarch64_el1_sync
              → arch_intr_dispatch → aarch64 backend

No real kernel build or QEMU is needed: every fixture stages a *fake*
``llvm-nm`` / ``llvm-objdump`` pair (executable scripts in a temp dir)
that replay production phase-one disassembly excerpts and an independent
explicit phase-two fixture manifest in the same tool format.  Mutating one line of the
staged text turns a proven edge into a wrong/unresolvable one.

Coverage (plan Step 3):

* per indirect form — direct call, tail branch, the x86
  ``-mcmodel=large`` ``movabs``-then-indirect-call/jump, the four stubs'
  ``leaq do_*`` + ``xchg`` into the FUNC slot, and the common
  ``error_code`` slot loaded into ``%rdx`` then ``callq *%rdx`` — three
  fixtures each: expected target (pass), wrong target (non-zero
  failure), unresolvable target (non-zero failure).  An unknown
  indirect form is never judged as success.
* missing / duplicate / weak backend definitions;
* the old sync assembly call target (``aarch64_el1_sync_fatal``) still
  in use;
* an x86 thin entry that bypasses the dispatcher;
* a second CR2 read inside the #PF chain (the retained #GP fatal
  diagnostic read must NOT count);
* the aarch64 early chain referencing ``__stack_chk_fail`` / an ordinary
  logger / an allocation;
* unexpected changes to the frame / gate / return labels;
* a cross-ISA dependency;
* the tool contract: empty/missing/unusable tool is a configuration
  error with a non-zero exit, a bare program name resolves through
  PATH, an overridden tool value takes effect, and the x86/ARM argument
  passing (elf + flags) is verified from the recorded fake-tool argv.

Run with::

    python3 -m unittest qemutests.test_intr_dispatch_audit
"""

from __future__ import annotations

import contextlib
import io
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TEST_MANIFEST = {
    "id": "test_intr_dispatch_audit",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["test_framework.audit_runners.unit"],
}

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from qemutests.intr_dispatch_audit import (  # noqa: E402
    OK_LINE, run_audit,
)

AUDIT = ROOT / "qemutests" / "intr_dispatch_audit.py"

# The fake tool prints its staged ``<name>.out`` and records the argv it
# was invoked with (arguments only, NUL-unit separated) into
# ``<name>.argvlog`` so the fixtures can pin the audit's argument
# passing.  Keyed on basename: a bare name resolved via PATH and the
# absolute path produce the same key.
FAKE_TOOL_SCRIPT = """#!/usr/bin/env python3
import os, sys
here = os.path.dirname(os.path.realpath(__file__))
key = os.path.basename(sys.argv[0])
with open(os.path.join(here, key + ".argvlog"), "a") as f:
    f.write("\\x1f".join(sys.argv[1:]) + "\\n")
with open(os.path.join(here, key + ".out")) as f:
    sys.stdout.write(f.read())
"""


def _write_fake_tool(tmpdir: Path, name: str, out_text: str) -> str:
    (tmpdir / f"{name}.out").write_text(out_text, encoding="utf-8")
    script = tmpdir / name
    script.write_text(FAKE_TOOL_SCRIPT, encoding="utf-8")
    script.chmod(0o755)
    return str(script)


def _argv_log(tmpdir: Path, name: str):
    p = tmpdir / f"{name}.argvlog"
    if not p.exists():
        return []
    return [line.split("\x1f") for line in p.read_text().splitlines()]


def _x86_line(addr: int, hexbytes: str, text: str) -> str:
    """One ``llvm-objdump -d`` x86 line in the production's layout.

    The byte column is padded exactly as the production tool prints it
    (21 columns for up to 7 bytes, 29 for 8..10 bytes), so a fixture
    line is byte-identical to the real disassembly.
    """
    width = 21 if len(hexbytes.split()) <= 7 else 29
    return f"{addr:016x}: {hexbytes:<{width}}\t{text}"


def _a64_line(addr: int, hexbytes: str, text: str) -> str:
    """One ``llvm-objdump -d`` aarch64 line in the production's layout."""
    return f"{addr:016x}: {hexbytes:<13}\t{text}"


def _mutate(world: str, addr: int, old: str, new: str) -> str:
    """Replace the instruction text at ``addr`` in an objdump world.

    The anchor must be present and unambiguous: a mutation that
    silently does not apply would turn a negative fixture into a
    false green, so a missing anchor raises instead.
    """
    prefix = f"{addr:016x}: "
    lines = world.splitlines()
    hits = [i for i, line in enumerate(lines) if line.startswith(prefix)]
    if len(hits) != 1:
        raise AssertionError(
            f"mutation anchor {addr:#x} matches {len(hits)} lines in the "
            "fixture world (exactly one expected)")
    head, _, text = lines[hits[0]].partition("\t")
    if old not in text:
        raise AssertionError(
            f"mutation anchor {old!r} is absent from the fixture line "
            f"{lines[hits[0]]!r}")
    lines[hits[0]] = head + "\t" + text.replace(old, new)
    return "\n".join(lines) + "\n"


def _garble(world: str, addr: int) -> str:
    """Replace the whole instruction at ``addr`` with an unrecognised one.

    Used by the "unknown format" fixtures: an instruction shape the
    parser does not know must never be judged as a proven edge.
    """
    prefix = f"{addr:016x}: "
    lines = world.splitlines()
    hits = [i for i, line in enumerate(lines) if line.startswith(prefix)]
    if len(hits) != 1:
        raise AssertionError(
            f"garble anchor {addr:#x} matches {len(hits)} lines in the "
            "fixture world (exactly one expected)")
    head, _, _text = lines[hits[0]].partition("\t")
    lines[hits[0]] = head + "\tud2"
    return "\n".join(lines) + "\n"


def _errors_mention(errors, needles, *, any_of=False, lower=False):
    """True when some audit diagnosis mentions the expected text.

    ``needles`` holds the substrings the diagnosis has to contain.  By
    default *every* needle must appear in the *same* message; with
    ``any_of=True`` one needle in one message is enough, and with
    ``lower=True`` the comparison ignores case.
    """

    def hit(error: str) -> bool:
        text = error.lower() if lower else error
        wanted = [n.lower() for n in needles] if lower else list(needles)
        if any_of:
            return any(n in text for n in wanted)
        return all(n in text for n in wanted)

    return any(hit(e) for e in errors)


# ────────────────────────────────────────────────────────────────────
# Ground-truth fixture worlds (format copied from the production ELFs).
# ────────────────────────────────────────────────────────────────────

X86_NM = """\
ffff8000001047f0 t ret_from_exception
ffff80000015a000 T do_system_call
ffff8000001047f3 T ret_from_intr
ffff80000010484b t divide_error
ffff800000104859 t error_code
ffff800000104932 t undefined_opcode
ffff8000001049af t general_protection
ffff8000001049c0 t page_fault
ffff800000105d8c T __stack_chk_fail
ffff80000013cd80 T arch_intr_dispatch
ffff8000001499f0 T arch_intr_handle_sync
ffff8000001499b8 T arch_intr_bad_event
ffff800000149b00 T arch_intr_handle_irq
ffff800000149b10 T x86_intr_decode
ffff80000014aaf0 T x86_handle_divide_error
ffff80000014ac40 T do_divide_error
ffff80000014b200 T do_undefined_opcode
ffff80000014bbc0 T x86_handle_undefined_opcode
ffff80000014bfb0 T do_general_protection
ffff80000014c030 T x86_handle_general_protection
ffff80000014c100 T x86_handle_page_fault
ffff80000014d120 T do_page_fault
ffff800000150ae0 T arch_early_putc
ffff800000150b10 T arch_early_puts
"""

_X86_ERROR_CODE = """\
ffff800000104859 <error_code>:
ffff800000104859: 50                   	pushq	%rax
ffff80000010485a: 48 8c c0             	movq	%es, %rax
ffff80000010485d: 50                   	pushq	%rax
ffff80000010485e: 48 8c d8             	movq	%ds, %rax
ffff800000104861: 50                   	pushq	%rax
ffff800000104862: 48 31 c0             	xorq	%rax, %rax
ffff800000104865: 55                   	pushq	%rbp
ffff800000104866: 57                   	pushq	%rdi
ffff800000104867: 56                   	pushq	%rsi
ffff800000104868: 52                   	pushq	%rdx
ffff800000104869: 51                   	pushq	%rcx
ffff80000010486a: 53                   	pushq	%rbx
ffff80000010486b: 41 50                	pushq	%r8
ffff80000010486d: 41 51                	pushq	%r9
ffff80000010486f: 41 52                	pushq	%r10
ffff800000104871: 41 53                	pushq	%r11
ffff800000104873: 41 54                	pushq	%r12
ffff800000104875: 41 55                	pushq	%r13
ffff800000104877: 41 56                	pushq	%r14
ffff800000104879: 41 57                	pushq	%r15
ffff80000010487b: fc                   	cld
ffff80000010487c: 48 8b b4 24 90 00 00 00      	movq	0x90(%rsp), %rsi
ffff800000104884: 48 8b 94 24 88 00 00 00      	movq	0x88(%rsp), %rdx
ffff80000010488c: 48 c7 c7 10 00 00 00 	movq	$0x10, %rdi
ffff800000104893: 48 8e df             	movq	%rdi, %ds
ffff800000104896: 48 8e c7             	movq	%rdi, %es
ffff800000104899: 48 89 e7             	movq	%rsp, %rdi
ffff80000010489c: ff d2                	callq	*%rdx
ffff80000010489e: 90                   	leaq	0x0(%rip), %rcx # 0xffff80000014d120 <do_page_fault>
ffff8000001048a5: 90                   	cmpq	%rcx, 0x88(%rsp)
ffff8000001048ad: 90                   	jne	0xffff8000001048b9 <error_code+0x60>
ffff8000001048af: 83 f8 01             	cmpl	$0x1, %eax
ffff8000001048b2: 90                   	je	0xffff8000001047f0 <ret_from_exception>
ffff8000001048b5: 90                   	jmp	0xffff8000001047f3 <ret_from_intr>
ffff8000001048b9: 90                   	leaq	0x0(%rip), %rcx # 0xffff80000015a000 <do_system_call>
ffff8000001048c0: 90                   	cmpq	%rcx, 0x88(%rsp)
ffff8000001048c4: 90                   	je	0xffff8000001047f3 <ret_from_intr>
ffff8000001048c8: 90                   	jmp	0xffff8000001047f0 <ret_from_exception>
"""

X86_DISASM = """\
Disassembly of section .text:

ffff80000010484b <divide_error>:
ffff80000010484b: 6a 00                	pushq	$0x0
ffff80000010484d: 50                   	pushq	%rax
ffff80000010484e: 48 8d 05 eb 63 04 00 	leaq	0x463eb(%rip), %rax     # 0xffff80000014ac40 <do_divide_error>
ffff800000104855: 48 87 04 24          	xchgq	%rax, (%rsp)

""" + _X86_ERROR_CODE + """
ffff800000104932 <undefined_opcode>:
ffff800000104932: 6a 00                	pushq	$0x0
ffff800000104934: 50                   	pushq	%rax
ffff800000104935: 48 8d 05 c4 68 04 00 	leaq	0x468c4(%rip), %rax     # 0xffff80000014b200 <do_undefined_opcode>
ffff80000010493c: 48 87 04 24          	xchgq	%rax, (%rsp)
ffff800000104940: e9 14 ff ff ff       	jmp	0xffff800000104859 <error_code>

ffff8000001049af <general_protection>:
ffff8000001049af: 50                   	pushq	%rax
ffff8000001049b0: 48 8d 05 f9 75 04 00 	leaq	0x475f9(%rip), %rax     # 0xffff80000014bfb0 <do_general_protection>
ffff8000001049b7: 48 87 04 24          	xchgq	%rax, (%rsp)
ffff8000001049bb: e9 99 fe ff ff       	jmp	0xffff800000104859 <error_code>

ffff8000001049c0 <page_fault>:
ffff8000001049c0: 50                   	pushq	%rax
ffff8000001049c1: 0f 20 d0             	movq	%cr2, %rax
ffff8000001049c4: 52                   	pushq	%rdx
ffff8000001049c5: 48 c7 c2 00 80 ff ff 	movq	$-0x8000, %rdx          # imm = 0x8000
ffff8000001049cc: 48 21 e2             	andq	%rsp, %rdx
ffff8000001049cf: 48 89 82 50 06 00 00 	movq	%rax, 0x650(%rdx)
ffff8000001049d6: 5a                   	popq	%rdx
ffff8000001049d7: 48 8d 05 42 87 04 00 	leaq	0x48742(%rip), %rax     # 0xffff80000014d120 <do_page_fault>
ffff8000001049de: 48 87 04 24          	xchgq	%rax, (%rsp)
ffff8000001049e2: e9 72 fe ff ff       	jmp	0xffff800000104859 <error_code>

ffff80000013cd80 <arch_intr_dispatch>:
ffff80000013cd80: 48 85 ff             	testq	%rdi, %rdi
ffff80000013cd83: 74 28                	je	0xffff80000013cdad <arch_intr_dispatch+0x2d>
ffff80000013cd85: 48 85 f6             	testq	%rsi, %rsi
ffff80000013cd88: 74 23                	je	0xffff80000013cdad <arch_intr_dispatch+0x2d>
ffff80000013cd8a: 8b 07                	movl	(%rdi), %eax
ffff80000013cd8c: 83 f8 01             	cmpl	$0x1, %eax
ffff80000013cd8f: 74 10                	je	0xffff80000013cda1 <arch_intr_dispatch+0x21>
ffff80000013cd91: 85 c0                	testl	%eax, %eax
ffff80000013cd93: 75 18                	jne	0xffff80000013cdad <arch_intr_dispatch+0x2d>
ffff80000013cd95: 48 b8 f0 99 14 00 00 80 ff ff	movabsq	$-0x7fffffeb6610, %rax # imm = 0xFFFF8000001499F0
ffff80000013cd9f: ff e0                	jmpq	*%rax
ffff80000013cda1: 48 b8 00 9b 14 00 00 80 ff ff	movabsq	$-0x7fffffeb6500, %rax # imm = 0xFFFF800000149B00
ffff80000013cdab: ff e0                	jmpq	*%rax
ffff80000013cdad: 55                   	pushq	%rbp
ffff80000013cdae: 48 89 e5             	movq	%rsp, %rbp
ffff80000013cdb1: 48 b8 b8 99 14 00 00 80 ff ff	movabsq	$-0x7fffffeb6648, %rax # imm = 0xFFFF8000001499B8
ffff80000013cdbb: ff d0                	callq	*%rax
ffff80000013cdbd: cc                   	int3

ffff8000001499f0 <arch_intr_handle_sync>:
ffff800000149a0d: 48 b8 10 9b 14 00 00 80 ff ff	movabsq	$-0x7fffffeb64f0, %rax # imm = 0xFFFF800000149B10
ffff800000149a1b: ff d0                	callq	*%rax
ffff800000149a1d: 85 c0                	testl	%eax, %eax
ffff800000149a1f: 74 70                	je	0xffff800000149a91 <arch_intr_handle_sync+0xa1>
ffff800000149a91: 48 b8 00 c1 14 00 00 80 ff ff	movabsq	$-0x7fffffeb3f00, %rax # imm = 0xFFFF80000014C100
ffff800000149a9b: ff 24 c8             	jmpq	*(%rax,%rcx,8)

ffff8000001499b8 <arch_intr_bad_event>:
ffff8000001499bd: 48 bf ab 5d 17 00 00 80 ff ff	movabsq	$-0x7fffffe8a255, %rdi # imm = 0xFFFF800000175DAB
ffff8000001499c7: 48 b8 10 0b 15 00 00 80 ff ff	movabsq	$-0x7fffffeaf4f0, %rax # imm = 0xFFFF800000150B10
ffff8000001499d1: ff d0                	callq	*%rax
ffff8000001499d3: 48 b8 e0 0a 15 00 00 80 ff ff	movabsq	$-0x7fffffeaf520, %rax # imm = 0xFFFF800000150AE0
ffff8000001499dd: ff d0                	callq	*%rax
ffff8000001499df: f4                   	hlt

ffff800000149b00 <arch_intr_handle_irq>:
ffff800000149b04: 48 b8 b8 99 14 00 00 80 ff ff	movabsq	$-0x7fffffeb6648, %rax # imm = 0xFFFF8000001499B8
ffff800000149b0e: ff d0                	callq	*%rax

ffff800000149b10 <x86_intr_decode>:
ffff800000149b50: 48 be 30 c0 17 00 00 80 ff ff	movabsq	$-0x7fffffe83fd0, %rsi # imm = 0xFFFF80000017C030
ffff800000149b5a: ff 24 d6             	jmpq	*(%rsi,%rdx,8)
ffff800000149b5d: c3                   	retq

ffff80000014ac40 <do_divide_error>:
ffff80000014ac64: 48 b8 10 9b 14 00 00 80 ff ff	movabsq	$-0x7fffffeb64f0, %rax # imm = 0xFFFF800000149B10
ffff80000014ac7d: ff d0                	callq	*%rax
ffff80000014ac7f: 48 b8 80 cd 13 00 00 80 ff ff	movabsq	$-0x7fffffec3280, %rax # imm = 0xFFFF80000013CD80
ffff80000014ac8f: ff d0                	callq	*%rax
ffff80000014ac91: c3                   	retq

ffff80000014b200 <do_undefined_opcode>:
ffff80000014b224: 48 b8 10 9b 14 00 00 80 ff ff	movabsq	$-0x7fffffeb64f0, %rax # imm = 0xFFFF800000149B10
ffff80000014b240: ff d0                	callq	*%rax
ffff80000014b242: 48 b8 80 cd 13 00 00 80 ff ff	movabsq	$-0x7fffffec3280, %rax # imm = 0xFFFF80000013CD80
ffff80000014b252: ff d0                	callq	*%rax
ffff80000014b254: c3                   	retq

ffff80000014bfb0 <do_general_protection>:
ffff80000014bfd4: 48 b8 10 9b 14 00 00 80 ff ff	movabsq	$-0x7fffffeb64f0, %rax # imm = 0xFFFF800000149B10
ffff80000014bff0: ff d0                	callq	*%rax
ffff80000014bff2: 48 b8 80 cd 13 00 00 80 ff ff	movabsq	$-0x7fffffec3280, %rax # imm = 0xFFFF80000013CD80
ffff80000014c002: ff d0                	callq	*%rax
ffff80000014c004: c3                   	retq

ffff80000014d120 <do_page_fault>:
ffff80000014d133: 49 bf 78 a6 18 00 00 80 ff ff	movabsq	$-0x7fffffe75988, %r15 # imm = 0xFFFF80000018A678
ffff80000014d144: 41 0f 20 d0          	movq	%cr2, %r8
ffff80000014d148: 48 b8 10 9b 14 00 00 80 ff ff	movabsq	$-0x7fffffeb64f0, %rax # imm = 0xFFFF800000149B10
ffff80000014d161: ff d0                	callq	*%rax
ffff80000014d163: 48 b8 80 cd 13 00 00 80 ff ff	movabsq	$-0x7fffffec3280, %rax # imm = 0xFFFF80000013CD80
ffff80000014d173: ff d0                	callq	*%rax
ffff80000014d175: c3                   	retq

ffff80000014c030 <x86_handle_general_protection>:
ffff80000014bd47: 41 0f 20 d0          	movq	%cr2, %r8
ffff80000014bd50: c3                   	retq

ffff80000014c100 <x86_handle_page_fault>:
ffff80000014c110: 48 89 f0             	movq	%rsi, %rax
ffff80000014c114: c3                   	retq
"""

A64_NM = """\
ffff000040094104 T arch_intr_dispatch
ffff000040097004 T arch_intr_handle_sync
ffff000040097108 T arch_intr_handle_irq
ffff000040097990 T aarch64_intr_decode_sync
ffff000040097a74 T aarch64_intr_decode_irq
ffff000040097ca4 T aarch64_el1_sync
ffff0000400a2ba4 T arch_intr_bad_event
ffff0000400a2bd0 T aarch64_el1_sync_fatal
ffff0000400a3000 T exception_vectors
ffff0000400a3800 T el1_irq_entry
ffff0000400a3864 t restore_pt_regs
ffff0000400a3864 T arch_context_restore_frame
ffff0000400a38b8 T aarch64_el0_restore
ffff0000400a3900 T el1_sync_entry
ffff0000400a3a00 t el0_irq_entry
ffff0000400a3b00 t el0_sync_entry
ffff0000400a3c00 T aarch64_el0_irq
ffff0000400a3d00 T aarch64_el0_sync_route
ffff0000400a3e00 T aarch64_user_task_sync
ffff0000400a3e80 T aarch64_user_frame_is_valid
ffff0000400a3f00 T aarch64_user_image_load
ffff0000400a4000 T aarch64_user_task_spawn
ffff0000400a4100 T aarch64_pt_root_unpublish_local
ffff0000400a4180 T arch_task_prepare_user_entry
ffff0000400a4200 t aarch64_user_first_entry
ffff0000400971f4 T gic_dev_current
ffff0000400978d4 T gic_dev_dispatch
ffff0000400a0a80 T arch_early_putc
ffff0000400a0a84 T arch_early_puts
ffff000040097080 T aarch64_unwind_fixup
ffff0000400970c0 T aarch64_uaccess_fixup
ffff000040097180 T aarch64_user_current_mm
ffff000040097200 T aarch64_user_syscall
ffff000040097300 T syscall_dispatch
ffff000040097380 T syscall_has_handler
ffff000040097400 T aarch64_copy_from_user_raw
ffff000040097440 T aarch64_copy_to_user_raw
ffff000040097480 T aarch64_uaccess_load
ffff0000400974c0 T aarch64_uaccess_store
ffff000040097500 T aarch64_uaccess_fault
ffff000040097540 T copy_from_user_ft_res
ffff000040097580 T copy_to_user_ft_res
ffff0000400975c0 T syscall_check_user_range
ffff0000400975e0 T syscall_prepare_user_write
ffff0000400975f0 T syscall_strnlen_user
ffff000040097600 T aarch64_user_vm_fault
ffff000040097640 T arch_syscall_user_vm
ffff000040097680 T sys_mm_dispatch
ffff0000400976a0 T sys_native_fork
ffff0000400976e0 T sched_fork
ffff000040097720 T user_vm_cow_fault
ffff000040097760 T user_vm_prepare_copy
ffff0000400977a0 T arch_user_vm_replace_cow
ffff0000400977c0 T sys_native_waitpid
ffff000040097800 T do_waitpid
ffff000040097820 T sys_native_exec
ffff000040097860 T sched_exec
ffff0000400978a0 T sched_exec_commit_prepared
ffff0000400978e0 T arch_exec_validate
ffff000040097920 T arch_exec_prepare
ffff000040097960 T arch_exec_commit
ffff0000400979a0 T arch_exec_finish
ffff000040097b00 T sys_native_kill
ffff000040097b40 T task_send_signal
ffff000040097b80 T signal_pgrp
ffff000040097bc0 T sys_native_signal
ffff000040097c00 T sys_native_sigprocmask
ffff000040097c40 T sys_native_sigreturn
ffff000040097c80 T arch_syscall_sigreturn
ffff000040097cc0 T arch_do_signal_delivery
ffff0000400a4300 T context_run_return_work
ffff0000400a4340 T arch_context_run_deferred_work
ffff0000400a4380 T arch_context_reschedule_return
ffff0000400a43c0 T arch_context_deliver_return_signals
ffff0000400a4400 T aarch64_vm_irq_enter
ffff0000400a4420 T aarch64_vm_irq_leave
"""

# The 16 VBAR slots at 128-byte stride; slots 4 (+0x200, EL1h sync) and
# 5 (+0x280, EL1h IRQ) branch to the real entries, slots 8 (+0x400, EL0
# sync) and 9 (+0x480, EL0 IRQ) to the lower-EL entries, the rest
# self-loop.
_SLOTS = []
for _i in range(16):
    _addr = 0xFFFF0000400A3000 + _i * 0x80
    if _i == 4:
        _line = (f"ffff0000{0x400a3000 + 0x200:08x}: 140001c0     \t"
                 f"b\t0xffff0000400a3900 <el1_sync_entry>")
    elif _i == 5:
        _line = (f"ffff0000{0x400a3000 + 0x280:08x}: 14000160     \t"
                 f"b\t0xffff0000400a3800 <el1_irq_entry>")
    elif _i == 8:
        _line = (f"ffff0000{0x400a3000 + 0x400:08x}: 14000180     \t"
                 f"b\t0xffff0000400a3b00 <el0_sync_entry>")
    elif _i == 9:
        _line = (f"ffff0000{0x400a3000 + 0x480:08x}: 14000140     \t"
                 f"b\t0xffff0000400a3a00 <el0_irq_entry>")
    else:
        _line = (f"ffff0000{0x400a3000 + _i * 0x80:08x}: 14000000     \t"
                 f"b\t0xffff0000{0x400a3000 + _i * 0x80:08x} "
                 f"<exception_vectors+0x{_i * 0x80:x}>")
    _SLOTS.append(_line)

A64_DISASM = """\
Disassembly of section .text:

ffff0000400a3000 <exception_vectors>:
""" + "\n".join(_SLOTS) + """

ffff0000400a3864 <arch_context_restore_frame>:
ffff0000400a3864: f9407fe1     	ldr	x1, [sp, #0xf8]
ffff0000400a3868: d5184101     	msr	SP_EL0, x1
ffff0000400a386c: f94083e1     	ldr	x1, [sp, #0x100]
ffff0000400a3870: d5184021     	msr	ELR_EL1, x1
ffff0000400a3874: f94087e1     	ldr	x1, [sp, #0x108]
ffff0000400a3878: d5184001     	msr	SPSR_EL1, x1
ffff0000400a387c: f9407be1     	ldr	x30, [sp, #0xf0]
ffff0000400a3880: a94e77fc     	ldp	x28, x29, [sp, #0xe0]
ffff0000400a3884: a94d6ffa     	ldp	x26, x27, [sp, #0xd0]
ffff0000400a3888: a94c67f8     	ldp	x24, x25, [sp, #0xc0]
ffff0000400a388c: a94b5ff6     	ldp	x22, x23, [sp, #0xb0]
ffff0000400a3890: a94a57f4     	ldp	x20, x21, [sp, #0xa0]
ffff0000400a3894: a9494ff2     	ldp	x18, x19, [sp, #0x90]
ffff0000400a3898: a94847f0     	ldp	x16, x17, [sp, #0x80]
ffff0000400a389c: a9473fee     	ldp	x14, x15, [sp, #0x70]
ffff0000400a38a0: a94637ec     	ldp	x12, x13, [sp, #0x60]
ffff0000400a38a4: a9452fea     	ldp	x10, x11, [sp, #0x50]
ffff0000400a38a8: a94427e8     	ldp	x8, x9, [sp, #0x40]
ffff0000400a38ac: a9431fe6     	ldp	x6, x7, [sp, #0x30]
ffff0000400a38b0: a94217e4     	ldp	x4, x5, [sp, #0x20]
ffff0000400a38b4: a9410fe2     	ldp	x2, x3, [sp, #0x10]
ffff0000400a38b4: a94007e0     	ldp	x0, x1, [sp]
ffff0000400a38b6: 910443ff     	add	sp, sp, #0x110
ffff0000400a38b7: d69f03e0     	eret

ffff0000400a38b8 <aarch64_el0_restore>:
ffff0000400a38b8: 9100001f     	mov	sp, x0
ffff0000400a38bc: 17ffffea     	b	0xffff0000400a3864 <arch_context_restore_frame>

ffff0000400a4180 <arch_task_prepare_user_entry>:
ffff0000400a4180: d65f03c0     	ret

ffff0000400a4200 <aarch64_user_first_entry>:
ffff0000400a4200: 52800021     	mov	w1, #0x1
ffff0000400a4204: 9400003f     	bl	0xffff0000400a4300 <context_run_return_work>
ffff0000400a4208: 97fffdaa     	bl	0xffff0000400a38b8 <aarch64_el0_restore>

ffff0000400a4300 <context_run_return_work>:
ffff0000400a4300: 94000010     	bl	0xffff0000400a4340 <arch_context_run_deferred_work>
ffff0000400a4304: 9400001f     	bl	0xffff0000400a4380 <arch_context_reschedule_return>
ffff0000400a4308: 9400002e     	bl	0xffff0000400a43c0 <arch_context_deliver_return_signals>
ffff0000400a430c: d65f03c0     	ret

ffff0000400a43c0 <arch_context_deliver_return_signals>:
ffff0000400a43c0: 97ffd640     	bl	0xffff000040097cc0 <arch_do_signal_delivery>
ffff0000400a43c4: d65f03c0     	ret

ffff0000400a3900 <el1_sync_entry>:
ffff0000400a3900: d10443ff     	sub	sp, sp, #0x110
ffff0000400a3904: a90007e0     	stp	x0, x1, [sp]
ffff0000400a3960: 94000980     	bl	0xffff000040097ca4 <aarch64_el1_sync>
ffff0000400a3964: 17ffffc0     	b	0xffff0000400a3864 <restore_pt_regs>

ffff000040097ca4 <aarch64_el1_sync>:
ffff000040097ca8: 94000cf6     	bl	0xffff000040097080 <aarch64_unwind_fixup>
ffff000040097cb0: 94000d04     	bl	0xffff0000400970c0 <aarch64_uaccess_fixup>
ffff000040097cc8: 97ffff32     	bl	0xffff000040097990 <aarch64_intr_decode_sync>
ffff000040097cd4: 97fff10c     	bl	0xffff000040094104 <arch_intr_dispatch>
ffff000040097ce0: 94002bb1     	bl	0xffff0000400a2ba4 <arch_intr_bad_event>

ffff000040097080 <aarch64_unwind_fixup>:
ffff000040097084: d65f03c0     	ret

ffff0000400970c0 <aarch64_uaccess_fixup>:
ffff0000400970e0: 94000028     	bl	0xffff000040097180 <aarch64_user_current_mm>
ffff0000400970e4: d65f03c0     	ret

ffff000040097180 <aarch64_user_current_mm>:
ffff000040097184: d65f03c0     	ret

ffff000040097480 <aarch64_uaccess_load>:
ffff000040097480: 38400823     	ldtrb	w3, [x1]
ffff000040097484: d65f03c0     	ret

ffff0000400974c0 <aarch64_uaccess_store>:
ffff0000400974c0: 38000803     	sttrb	w3, [x0]
ffff0000400974c4: d65f03c0     	ret

ffff000040097500 <aarch64_uaccess_fault>:
ffff000040097500: 128001a0     	mov	w0, #-0xe       // =-14
ffff000040097504: d65f03c0     	ret

ffff000040097200 <aarch64_user_syscall>:
ffff000040097230: 94000034     	bl	0xffff000040097300 <syscall_dispatch>
ffff000040097234: 52800021     	mov	w1, #0x1
ffff000040097238: 94003432     	bl	0xffff0000400a4300 <context_run_return_work>
ffff00004009723c: d65f03c0     	ret

ffff0000400a3e00 <aarch64_user_task_sync>:
ffff0000400a3e38: 94000df2     	bl	0xffff000040097600 <aarch64_user_vm_fault>
ffff0000400a3e40: 52800021     	mov	w1, #0x1
ffff0000400a3e44: 9400012f     	bl	0xffff0000400a4300 <context_run_return_work>
ffff0000400a3e48: 17fffff0     	b	0xffff000040097200 <aarch64_user_syscall>
ffff0000400a3e4c: d65f03c0     	ret

ffff000040097600 <aarch64_user_vm_fault>:
ffff000040097604: 94000047     	bl	0xffff000040097720 <user_vm_cow_fault>
ffff000040097608: d65f03c0     	ret

ffff000040097640 <arch_syscall_user_vm>:
ffff000040097644: d65f03c0     	ret

ffff000040097680 <sys_mm_dispatch>:
ffff000040097684: 17ffffef     	b	0xffff000040097640 <arch_syscall_user_vm>

ffff0000400976a0 <sys_native_fork>:
ffff0000400976a4: 9400000f     	bl	0xffff0000400976e0 <sched_fork>
ffff0000400976a8: d65f03c0     	ret

ffff0000400976e0 <sched_fork>:
ffff0000400976e4: d65f03c0     	ret

ffff000040097720 <user_vm_cow_fault>:
ffff000040097724: d65f03c0     	ret

ffff000040097760 <user_vm_prepare_copy>:
ffff000040097764: 9400000f     	bl	0xffff0000400977a0 <arch_user_vm_replace_cow>
ffff000040097768: d65f03c0     	ret

ffff0000400977a0 <arch_user_vm_replace_cow>:
ffff0000400977a4: d65f03c0     	ret

ffff0000400977c0 <sys_native_waitpid>:
ffff0000400977c4: 9400000f     	bl	0xffff000040097800 <do_waitpid>
ffff0000400977c8: d65f03c0     	ret

ffff000040097800 <do_waitpid>:
ffff000040097804: d65f03c0     	ret

ffff000040097820 <sys_native_exec>:
ffff000040097824: 9400000f     	bl	0xffff000040097860 <sched_exec>
ffff000040097828: d65f03c0     	ret

ffff000040097860 <sched_exec>:
ffff000040097864: 9400001f     	bl	0xffff0000400978e0 <arch_exec_validate>
ffff000040097868: 9400002e     	bl	0xffff000040097920 <arch_exec_prepare>
ffff00004009786c: 1400000d     	b	0xffff0000400978a0 <sched_exec_commit_prepared>

ffff0000400978a0 <sched_exec_commit_prepared>:
ffff0000400978a4: 9400002f     	bl	0xffff000040097960 <arch_exec_commit>
ffff0000400978a8: 9400003e     	bl	0xffff0000400979a0 <arch_exec_finish>
ffff0000400978ac: d65f03c0     	ret

ffff0000400978e0 <arch_exec_validate>:
ffff0000400978e4: d65f03c0     	ret

ffff000040097920 <arch_exec_prepare>:
ffff000040097924: d65f03c0     	ret

ffff000040097960 <arch_exec_commit>:
ffff000040097964: d65f03c0     	ret

ffff0000400979a0 <arch_exec_finish>:
ffff0000400979a4: d65f03c0     	ret

ffff000040097b00 <sys_native_kill>:
ffff000040097b04: 9400000f     	bl	0xffff000040097b40 <task_send_signal>
ffff000040097b08: d65f03c0     	ret

ffff000040097b40 <task_send_signal>:
ffff000040097b44: d65f03c0     	ret

ffff000040097b80 <signal_pgrp>:
ffff000040097b84: d65f03c0     	ret

ffff000040097bc0 <sys_native_signal>:
ffff000040097bc4: d65f03c0     	ret

ffff000040097c00 <sys_native_sigprocmask>:
ffff000040097c04: d65f03c0     	ret

ffff000040097c40 <sys_native_sigreturn>:
ffff000040097c44: 9400000f     	bl	0xffff000040097c80 <arch_syscall_sigreturn>
ffff000040097c48: d65f03c0     	ret

ffff000040097c80 <arch_syscall_sigreturn>:
ffff000040097c84: d65f03c0     	ret

ffff000040097cc0 <arch_do_signal_delivery>:
ffff000040097cc4: d65f03c0     	ret

ffff000040094104 <arch_intr_dispatch>:
ffff000040094104: b4000100     	cbz	x0, 0xffff000040094124 <arch_intr_dispatch+0x20>
ffff000040094108: b40000e1     	cbz	x1, 0xffff000040094124 <arch_intr_dispatch+0x20>
ffff00004009410c: b9400008     	ldr	w8, [x0]
ffff000040094110: 7100051f     	cmp	w8, #0x1
ffff000040094114: 54000060     	b.eq	0xffff000040094120 <arch_intr_dispatch+0x1c>
ffff000040094118: 35000068     	cbnz	w8, 0xffff000040094124 <arch_intr_dispatch+0x20>
ffff00004009411c: 14000bba     	b	0xffff000040097004 <arch_intr_handle_sync>
ffff000040094120: 14000bfa     	b	0xffff000040097108 <arch_intr_handle_irq>
ffff000040094124: a9bf7bfd     	stp	x29, x30, [sp, #-0x10]!
ffff000040094128: 910003fd     	mov	x29, sp
ffff00004009412c: 94003a9e     	bl	0xffff0000400a2ba4 <arch_intr_bad_event>

ffff000040097004 <arch_intr_handle_sync>:
ffff000040097030: 94000258     	bl	0xffff000040097990 <aarch64_intr_decode_sync>
ffff000040097040: 54000561     	b.ne	0xffff0000400970f4 <arch_intr_handle_sync+0xf0>
ffff0000400970e8: 9400000a     	bl	0xffff0000400a3e80 <aarch64_user_frame_is_valid>
ffff0000400970f4: 94002eac     	bl	0xffff0000400a2ba4 <arch_intr_bad_event>
ffff0000400970fc: 9400000a     	bl	0xffff0000400a3e00 <aarch64_user_task_sync>
ffff000040097104: 94002eb3     	bl	0xffff0000400a2bd0 <aarch64_el1_sync_fatal>

ffff000040097108 <arch_intr_handle_irq>:
ffff000040097124: 94000254     	bl	0xffff000040097a74 <aarch64_intr_decode_irq>
ffff0000400971cc: 9400000a     	bl	0xffff0000400971f4 <gic_dev_current>
ffff0000400971d4: 940001c0     	bl	0xffff0000400978d4 <gic_dev_dispatch>
ffff0000400971f0: 94002e6d     	bl	0xffff0000400a2ba4 <arch_intr_bad_event>
ffff0000400971f8: d65f03c0     	ret

ffff0000400a2ba4 <arch_intr_bad_event>:
ffff0000400a2bb4: d5034fdf     	msr	DAIFSet, #0xf
ffff0000400a2bbc: 97fff7b2     	bl	0xffff0000400a0a84 <arch_early_puts>
ffff0000400a2bc4: 97fff7af     	bl	0xffff0000400a0a80 <arch_early_putc>
ffff0000400a2bc8: d503207f     	wfi

ffff0000400a3a00 <el0_irq_entry>:
ffff0000400a3a00: d10443ff     	sub	sp, sp, #0x110
ffff0000400a3a04: a90007e0     	stp	x0, x1, [sp]
ffff0000400a3a5c: 910003e0     	mov	x0, sp
ffff0000400a3a60: 97ffbfbe     	bl	0xffff0000400a3c00 <aarch64_el0_irq>
ffff0000400a3a64: 17ffffa0     	b	0xffff0000400a3864 <arch_context_restore_frame>

ffff0000400a3b00 <el0_sync_entry>:
ffff0000400a3b00: d10443ff     	sub	sp, sp, #0x110
ffff0000400a3b04: a90007e0     	stp	x0, x1, [sp]
ffff0000400a3b5c: 910003e0     	mov	x0, sp
ffff0000400a3b60: d5385201     	mrs	x1, ESR_EL1
ffff0000400a3b64: d5386002     	mrs	x2, FAR_EL1
ffff0000400a3b68: 97ffe532     	bl	0xffff0000400a3d00 <aarch64_el0_sync_route>
ffff0000400a3b6c: 35ffefc0     	cbnz	w0, 0xffff0000400a3864 <arch_context_restore_frame>
ffff0000400a3b70: d5034fdf     	msr	DAIFSet, #0xf
ffff0000400a3b74: d503207f     	wfi

ffff0000400a3c00 <aarch64_el0_irq>:
ffff0000400a3c00: d10183ff     	sub	sp, sp, #0x60
ffff0000400a3c04: f9002bf3     	str	x19, [sp, #0x50]
ffff0000400a3c08: aa0003f3     	mov	x19, x0
ffff0000400a3c0c: 910023e0     	add	x0, sp, #0x8
ffff0000400a3c10: aa1303e1     	mov	x1, x19
ffff0000400a3c14: a9047bfd     	stp	x29, x30, [sp, #0x40]
ffff0000400a3c18: 910103fd     	add	x29, sp, #0x40
ffff0000400a3c1c: 97ffff60     	bl	0xffff000040097a74 <aarch64_intr_decode_irq>
ffff0000400a3c20: 52809008     	mov	w8, #0x480      // =1152
ffff0000400a3c24: 910023e0     	add	x0, sp, #0x8
ffff0000400a3c28: aa1303e1     	mov	x1, x19
ffff0000400a3c2c: f90017e8     	str	x8, [sp, #0x28]
ffff0000400a3c2e: 940001f4     	bl	0xffff0000400a4400 <aarch64_vm_irq_enter>
ffff0000400a3c30: 97ffe506     	bl	0xffff000040094104 <arch_intr_dispatch>
ffff0000400a3c34: 940001fb     	bl	0xffff0000400a4420 <aarch64_vm_irq_leave>
ffff0000400a3c38: 2a1f03e1     	mov	w1, wzr
ffff0000400a3c3c: aa1303e0     	mov	x0, x19
ffff0000400a3c40: 940001b0     	bl	0xffff0000400a4300 <context_run_return_work>
ffff0000400a3c44: a9447bfd     	ldp	x29, x30, [sp, #0x40]
ffff0000400a3c38: f9402bf3     	ldr	x19, [sp, #0x50]
ffff0000400a3c3c: 910183ff     	add	sp, sp, #0x60
ffff0000400a3c40: d65f03c0     	ret

ffff0000400a3d00 <aarch64_el0_sync_route>:
ffff0000400a3d00: a9bd7bfd     	stp	x29, x30, [sp, #-0x30]!
ffff0000400a3d04: f9000bf5     	str	x21, [sp, #0x10]
ffff0000400a3d08: aa0003f5     	mov	x21, x0
ffff0000400a3d0c: 910003fd     	mov	x29, sp
ffff0000400a3d10: a9024ff4     	stp	x20, x19, [sp, #0x20]
ffff0000400a3d14: aa0203f3     	mov	x19, x2
ffff0000400a3d18: aa0103f4     	mov	x20, x1
ffff0000400a3d1c: b4000460     	cbz	x0, 0xffff0000400a3d90 <aarch64_el0_sync_route+0x90>
ffff0000400a3d50: aa1503e0     	mov	x0, x21
ffff0000400a3d54: aa1403e1     	mov	x1, x20
ffff0000400a3d58: aa1303e2     	mov	x2, x19
ffff0000400a3d5c: 9400000a     	bl	0xffff000040094104 <arch_intr_dispatch>
ffff0000400a3d60: 52800020     	mov	w0, #0x1        // =1
ffff0000400a3d64: d65f03c0     	ret
ffff0000400a3d90: aa1503e0     	mov	x0, x21
ffff0000400a3d94: aa1403e1     	mov	x1, x20
ffff0000400a3d98: aa1303e2     	mov	x2, x19
ffff0000400a3d9c: 94001698     	bl	0xffff0000400a2bd0 <aarch64_el1_sync_fatal>
"""


# Independent installed-surface fixture manifest (never imports production lists).
SYNC_NAMES = "divide_error debug nmi int3 overflow bounds undefined_opcode dev_not_available double_fault coprocessor_segment_overrun invalid_TSS segment_not_present stack_segment_fault general_protection page_fault x87_FPU_error alignment_check machine_check SIMD_exception virtualization_exception".split()
SYNC_VECTORS = list(range(15)) + list(range(16, 21))
IRQ_VECTORS = list(range(0x20, 0x39)) + [0x39, 0x40, 0x41] + list(range(0x42, 0x80)) + [0xff]
ERROR_VECTORS = {8, 10, 11, 12, 13, 14, 17}
SAVE = ["%rax"] * 4 + ["%rbp", "%rdi", "%rsi", "%rdx", "%rcx", "%rbx"] + [f"%r{i}" for i in range(8, 16)]


def _phase2_world():
    nm, dis = X86_NM, X86_DISASM
    addresses = {line.split()[2]: int(line.split()[0], 16) for line in nm.splitlines()}
    next_addr = 0xffff800000200000
    def address(name):
        nonlocal nm, next_addr
        if name not in addresses:
            addresses[name] = next_addr
            nm += f"{next_addr:x} T {name}\n"
            next_addr += 0x200
        return addresses[name]
    def block(name, instructions):
        nonlocal dis
        base = address(name)
        dis += f"\n{base:x} <{name}>:\n"
        dis += "".join(_x86_line(base+i, "90", text.replace(" ", "\t", 1)) + "\n" for i, text in enumerate(instructions))
    def branch(op, target):
        return f"{op} 0x{address(target):x} <{target}>"
    for vector, name in zip(SYNC_VECTORS, SYNC_NAMES):
        if name in ("divide_error", "undefined_opcode", "general_protection", "page_fault"):
            continue
        entry = "do_" + name
        address(entry)
        if vector == 2:
            instructions = ["pushq %rax"] + [f"pushq {r}" for r in SAVE] + ["movq $0x0, %rsi", "movq %rsp, %rdi", branch("callq", entry), branch("jmp", "RESTORE_ALL")]
        else:
            instructions = ([] if vector in ERROR_VECTORS else ["pushq $0x0"]) + ["pushq %rax", f"leaq 0x0(%rip), %rax # 0x{address(entry):x} <{entry}>", "xchgq %rax, (%rsp)", branch("jmp", "error_code")]
        block(name, instructions)
        block(entry, [f"movabsq $0x{address('x86_intr_decode'):x}, %rax", "callq *%rax", f"movabsq $0x{address('arch_intr_dispatch'):x}, %rax", "callq *%rax", "retq"])
    block("RESTORE_ALL", [f"popq {r}" for r in reversed(SAVE[4:])] + ["popq %rax", "movq %rax, %ds", "popq %rax", "movq %rax, %es", "popq %rax", "addq $0x10, %rsp", "iretq"])
    # Restore-only and facade label are identical-address aliases, not separate blocks.
    nm += f"{address('RESTORE_ALL'):x} T x86_intr_restore_only\n"
    nm += f"{address('RESTORE_ALL'):x} T arch_context_restore_frame\n"
    addresses["arch_context_restore_frame"] = address("RESTORE_ALL")
    block("ret_from_exception", [branch("jmp", "RESTORE_ALL")])
    block("arch_task_prepare_user_entry", ["retq"])
    block("spawn_user_task", [branch("callq", "arch_task_prepare_user_entry"), "retq"])
    block("arch_fork_prepare_child", [branch("callq", "arch_task_prepare_user_entry"), "retq"])
    block("arch_context_run_deferred_work", ["retq"])
    block("arch_context_reschedule_return", ["retq"])
    block("arch_do_signal_delivery", ["retq"])
    block("arch_context_deliver_return_signals", [branch("callq", "arch_do_signal_delivery"), "retq"])
    block("context_run_return_work", [
        branch("callq", "arch_context_run_deferred_work"),
        branch("callq", "arch_context_reschedule_return"),
        branch("callq", "arch_context_deliver_return_signals"),
        "retq",
    ])
    block("ret_from_intr", [
        "cld",
        "movq %rsp, %rbx",
        "movq %rbx, %rdi",
        "movl $0x0, %esi",
        "andq $-0x10, %rsp",
        branch("callq", "context_run_return_work"),
        "movq %rbx, %rsp",
        branch("jmp", "arch_context_restore_frame"),
    ])
    block("do_system_call", [
        "movl $0x1, %esi",
        branch("callq", "context_run_return_work"),
        "retq",
    ])
    for vector in IRQ_VECTORS:
        name = f"IRQ{vector-32}_interrupt" if (vector < 0x38 or vector == 0x39 or (0x42 <= vector <= 0x7f)) else {0x38:"lapic_timer_stub", 0x40:"_intr_stub_tlb", 0x41:"_intr_stub_resched", 0xff:"lapic_spurious_stub"}[vector]
        target = "arch_irq_dispatch" if (vector < 0x38 or vector == 0x39 or (0x42 <= vector <= 0x7f)) else "generic_intr_dispatch" if vector in (0x40, 0x41) else "x86_irq_entry"
        saved = (["$0x0", "$0x0"] + SAVE[1:]) if vector == 0x38 else (["$0x0"] + SAVE)
        instructions = [f"pushq {r}" for r in saved] + ["movq %rsp, %rdi", f"movq $0x{vector:x}, %rsi"]
        if vector == 0xff:
            instructions += ["movq %rsp, %rbx", "andq $-0x10, %rsp", branch("callq", target), "movq %rbx, %rsp", branch("jmp", "RESTORE_ALL")]
        elif vector == 0x38:
            instructions += [branch("callq", target), branch("jmp", "ret_from_intr")]
        else:
            instructions += [f"leaq 0x0(%rip), %rax # 0x{address('ret_from_intr'):x} <ret_from_intr>", "pushq %rax", branch("jmp", target)]
        block(name, instructions)
    address("lapic_eoi")
    for name in ("x86_intr_decode_irq", "x86_handle_spurious_irq"):
        block(name, ["retq"])
    for name in ("arch_irq_dispatch", "generic_intr_dispatch", "x86_irq_entry"):
        block(name, [branch("callq", "x86_dispatch_irq"), "retq"])
    block("x86_dispatch_irq", [branch("callq", "x86_intr_decode_irq"), branch("callq", "arch_intr_dispatch"), "retq"])
    for name in ("x86_handle_device_irq", "x86_handle_lapic_timer_irq", "x86_handle_registered_irq"):
        address(name)
    # Preserve the old bad-event address/anchor for the negative fixture.
    dis = dis.replace("ffff800000149b0e: ff d0                \tcallq\t*%rax", "ffff800000149b0e: ff d0                \tcallq\t*%rax\n" + "\n".join(_x86_line(0xffff800000149b10+i, "90", branch("callq", name).replace(" ", "\t", 1)) for i, name in enumerate(("x86_intr_decode_irq", "x86_handle_device_irq", "x86_handle_lapic_timer_irq", "x86_handle_registered_irq", "x86_handle_spurious_irq"))))
    idt = address("IDT_Table")
    for installer, vectors in (("sys_vector_install", SYNC_VECTORS), ("arch_irq_install", list(range(32,56)) + [57] + list(range(66, 128))), ("lapic_timer_init", [56]), ("ipi_init", [64,65]), ("lapic_init", [255])):
        instructions = []
        for vector in vectors:
            name = SYNC_NAMES[SYNC_VECTORS.index(vector)] if vector in SYNC_VECTORS else f"IRQ{vector-32}_interrupt" if (vector < 56 or vector == 57 or (66 <= vector <= 127)) else {56:"lapic_timer_stub",64:"_intr_stub_tlb",65:"_intr_stub_resched",255:"lapic_spurious_stub"}[vector]
            ist = 3 if vector == 8 else 0 if vector == 14 or vector >=32 else 1
            # Vector 14 is an interrupt gate (delivery→stub CR2 snapshot
            # must stay atomic); mirrors the audit's expectation table.
            attr = 0xee if vector in (3, 4, 5) else 0x8e
            instructions += [f"movabsq $0x{address(name):x}, %rdx", f"movabsq $0x{idt+16*vector:x}, %rsi", f"movabsq $0x{idt+16*vector+8:x}, %rdi", "movl $0x80000, %eax", f"movl $0x{ist:x}, %ecx", "movw %dx, %ax", "andq $0x7, %rcx", f"addq $0x{attr<<8:x}, %rcx", "shlq $0x20, %rcx", "addq %rcx, %rax", "xorq %rcx, %rcx", "movl %edx, %ecx", "shrq $0x10, %rcx", "shlq $0x30, %rcx", "addq %rcx, %rax", "movq %rax, (%rsi)", "shrq $0x20, %rdx", "movq %rdx, (%rdi)"]
        block(installer, instructions + ["retq"])
    return nm, dis


X86_NM, X86_DISASM = _phase2_world()


# The exact bad-event DAIF line — shared by the fixture world and the
# early-chain mutations so the anchor cannot drift.
A64_BAD_EVENT_DAIF = "ffff0000400a2bb4: d5034fdf     \tmsr\tDAIFSet, #0xf"


def _drop_gate_install(world: str) -> str:
    """Remove the first gate installation from a disassembly world.

    One gate installation is the 13-instruction descriptor writer, so
    dropping one whole writer takes one vector out of the installed
    manifest — the ELF equivalent of "that vector is never installed".
    """
    lines = world.splitlines()
    head = next(i for i, line in enumerate(lines)
                if line.rstrip().endswith("<sys_vector_install>:"))
    start = next(i for i in range(head + 1, len(lines))
                 if "movabsq" in lines[i] and "%rdx" in lines[i])
    del lines[start:start + 13]
    return "\n".join(lines) + "\n"

class IntrDispatchAuditFixture(unittest.TestCase):
    """Common staging: fake tools over a mutated fixture world."""

    PROFILE_X86 = "x86_64-clang"
    PROFILE_A64 = "aarch64-clang"
    ELF = "/tmp/fake-kernel.elf"          # the fake tools never open it

    def setUp(self) -> None:
        self._tmp = tempfile.TemporaryDirectory(
            prefix="os01-intr-audit-")
        self.addCleanup(self._tmp.cleanup)
        self.tmp = Path(self._tmp.name)

    def stage(self, *, profile, nm_text, disasm_text,
              nm_name="fake-nm", objdump_name="fake-objdump"):
        self.profile = profile
        self.nm_tool = _write_fake_tool(self.tmp, nm_name, nm_text)
        self.objdump_tool = _write_fake_tool(self.tmp, objdump_name,
                                             disasm_text)

    def audit(self, *, repo_root=None, nm_tool=None, objdump_tool=None):
        return run_audit(
            profile=self.profile,
            elf=self.ELF,
            llvm_nm=nm_tool if nm_tool is not None else self.nm_tool,
            llvm_objdump=(objdump_tool if objdump_tool is not None
                          else self.objdump_tool),
            repo_root=str(repo_root if repo_root is not None else ROOT),
        )

    def audit_with_notes(self, *, repo_root=None, nm_tool=None,
                         objdump_tool=None):
        """Return ``(errors, notes)``.

        ``notes`` are the lines the audit printed while proving the
        edges: every proven edge is reported by name and by shape, so a
        positive fixture can pin that a *specific* edge was resolved to
        its expected target — not merely that no violation was reported.
        """
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            errors = self.audit(repo_root=repo_root, nm_tool=nm_tool,
                                objdump_tool=objdump_tool)
        return errors, buf.getvalue().splitlines()

    def stage_x86(self, nm_text=None, disasm_text=None, *,
                  nm_name="fake-nm", objdump_name="fake-objdump"):
        self.stage(profile=self.PROFILE_X86,
                   nm_text=X86_NM if nm_text is None else nm_text,
                   disasm_text=X86_DISASM if disasm_text is None
                   else disasm_text,
                   nm_name=nm_name, objdump_name=objdump_name)

    def stage_a64(self, nm_text=None, disasm_text=None, *,
                  nm_name="fake-nm", objdump_name="fake-objdump"):
        self.stage(profile=self.PROFILE_A64,
                   nm_text=A64_NM if nm_text is None else nm_text,
                   disasm_text=A64_DISASM if disasm_text is None
                   else disasm_text,
                   nm_name=nm_name, objdump_name=objdump_name)


# ────────────────────────────────────────────────────────────────────
# The two worlds pass as-is.
# ────────────────────────────────────────────────────────────────────


class IntrDispatchAuditPositiveTests(IntrDispatchAuditFixture):

    def test_x86_production_shaped_world_passes(self):
        self.stage_x86()
        self.assertEqual(self.audit(), [])

    def test_aarch64_production_shaped_world_passes(self):
        self.stage_a64()
        self.assertEqual(self.audit(), [])

    def test_fixture_world_keeps_the_production_byte_layout(self):
        # The fixture worlds are byte-for-byte copies of the production
        # llvm-objdump output: the aarch64 byte column is 13 characters
        # wide, the x86 one 21 (up to 7 bytes) or 29 (8..10 bytes).  A
        # drifting anchor would silently turn a negative fixture into a
        # false green, so the layout is pinned here.
        for line in A64_DISASM.splitlines():
            if "\t" not in line or not line.startswith("ffff0000"):
                continue
            field = line.split("\t")[0]
            self.assertEqual(len(field) - len("ffff0000400a2bb4: "), 13,
                             line)
        for line in X86_DISASM.splitlines():
            if "\t" not in line or not line.startswith("ffff8000"):
                continue
            field = line.split("\t")[0]
            self.assertIn(len(field) - len("ffff8000001049c0: "), (21, 29),
                          line)
        # The shared bad-event anchor must still be the production line.
        self.assertIn(A64_BAD_EVENT_DAIF, A64_DISASM)


# ────────────────────────────────────────────────────────────────────
# Tool contract: empty / missing / PATH / override / argv pinning.
# ────────────────────────────────────────────────────────────────────


class IntrDispatchAuditToolTests(IntrDispatchAuditFixture):

    def test_empty_tool_argument_is_configuration_error(self):
        self.stage_x86()
        errors = self.audit(nm_tool="")
        self.assertTrue(errors)
        self.assertIn("llvm-nm", " ".join(errors))

    def test_missing_tool_is_configuration_error(self):
        self.stage_x86()
        errors = self.audit(objdump_tool="/no/such/llvm-objdump-here")
        self.assertTrue(errors)
        self.assertIn("llvm-objdump", " ".join(errors))

    def test_nonexecutable_tool_is_configuration_error(self):
        self.stage_x86()
        dead = self.tmp / "dead-nm"
        dead.write_text("#!/bin/sh\n", encoding="utf-8")
        errors = self.audit(nm_tool=str(dead))
        self.assertTrue(errors)

    def test_bare_program_name_resolves_through_path(self):
        self.stage_x86(nm_name="path-fake-nm",
                       objdump_name="path-fake-objdump")
        env_path = os.environ.get("PATH", "")
        try:
            os.environ["PATH"] = f"{self.tmp}:{env_path}"
            errors = run_audit(
                profile=self.PROFILE_X86, elf=self.ELF,
                llvm_nm="path-fake-nm", llvm_objdump="path-fake-objdump",
                repo_root=str(ROOT))
        finally:
            os.environ["PATH"] = env_path
        self.assertEqual(errors, [])

    def test_overridden_tool_value_takes_effect(self):
        # The SAME audit call, with only the nm tool swapped for one that
        # stages a symbol table whose dispatcher is missing: the override
        # must actually be used (failing), not silently ignored.
        self.stage_x86()
        bad_nm = X86_NM.replace(
            "ffff80000013cd80 T arch_intr_dispatch\n", "")
        bad_tool = _write_fake_tool(self.tmp, "overridden-nm", bad_nm)
        self.assertTrue(self.audit(nm_tool=bad_tool))
        self.assertEqual(self.audit(), [])

    def test_x86_arguments_passed_to_tools(self):
        self.stage_x86()
        self.assertEqual(self.audit(), [])
        nm_calls = _argv_log(self.tmp, "fake-nm")
        obj_calls = _argv_log(self.tmp, "fake-objdump")
        self.assertEqual(len(nm_calls), 1)
        self.assertEqual(nm_calls[0], [self.ELF])
        self.assertEqual(len(obj_calls), 1)
        argv = obj_calls[0]
        self.assertEqual(argv[0], "-d")
        self.assertTrue(argv[1].startswith("--disassemble-symbols="),
                        argv)
        self.assertEqual(argv[-1], self.ELF)
        # The x86 expectations must be requested from the tool.
        syms = argv[1].split("=", 1)[1].split(",")
        for sym in ("page_fault", "do_page_fault", "arch_intr_dispatch",
                    "x86_intr_decode", "error_code"):
            self.assertIn(sym, syms)

    def test_aarch64_arguments_passed_to_tools(self):
        self.stage_a64()
        self.assertEqual(self.audit(), [])
        obj_calls = _argv_log(self.tmp, "fake-objdump")
        self.assertEqual(len(obj_calls), 1)
        syms = obj_calls[0][1].split("=", 1)[1].split(",")
        for sym in ("exception_vectors", "el1_sync_entry",
                    "aarch64_el1_sync", "arch_intr_dispatch",
                    "arch_intr_handle_irq", "el0_sync_entry",
                    "el0_irq_entry", "aarch64_el0_sync_route",
                    "aarch64_el0_irq"):
            self.assertIn(sym, syms)

    def test_unknown_profile_is_rejected(self):
        self.stage(profile="riscv-clang", nm_text=X86_NM,
                   disasm_text=X86_DISASM)
        self.assertTrue(self.audit())

    def test_cli_missing_tool_exits_nonzero(self):
        proc = subprocess.run(
            [sys.executable, "-I", str(AUDIT),
             "--profile", self.PROFILE_X86, "--elf", self.ELF,
             "--llvm-nm", "", "--llvm-objdump", "llvm-objdump",
             "--repo-root", str(ROOT)],
            cwd=str(ROOT), capture_output=True, text=True, timeout=60)
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("llvm-nm", proc.stderr)

    def test_cli_pass_prints_ok_and_exits_zero(self):
        self.stage_x86()
        proc = subprocess.run(
            [sys.executable, "-I", str(AUDIT),
             "--profile", self.PROFILE_X86, "--elf", self.ELF,
             "--llvm-nm", self.nm_tool,
             "--llvm-objdump", self.objdump_tool,
             "--repo-root", str(ROOT)],
            cwd=str(ROOT), capture_output=True, text=True, timeout=60)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertIn(OK_LINE, proc.stdout)

    def test_cli_failure_exits_nonzero_with_diagnostic(self):
        self.stage_x86(disasm_text=_mutate(
            X86_DISASM, 0xFFFF8000001049D7,
            "# 0xffff80000014d120 <do_page_fault>",
            "# 0xffff800000199999 <mystery>"))
        proc = subprocess.run(
            [sys.executable, "-I", str(AUDIT),
             "--profile", self.PROFILE_X86, "--elf", self.ELF,
             "--llvm-nm", self.nm_tool,
             "--llvm-objdump", self.objdump_tool,
             "--repo-root", str(ROOT)],
            cwd=str(ROOT), capture_output=True, text=True, timeout=60)
        self.assertNotEqual(proc.returncode, 0)
        self.assertTrue(proc.stderr.strip())


# ────────────────────────────────────────────────────────────────────
# Strong-definition uniqueness of the four backend symbols.
# ────────────────────────────────────────────────────────────────────


class IntrDispatchAuditDefinitionTests(IntrDispatchAuditFixture):

    def test_missing_backend_definition_fails(self):
        self.stage_a64(nm_text=A64_NM.replace(
            "ffff000040097004 T arch_intr_handle_sync\n", ""))
        errors = self.audit()
        self.assertTrue(any("arch_intr_handle_sync" in e for e in errors))

    def test_duplicate_backend_definition_fails(self):
        self.stage_x86(nm_text=X86_NM +
                       "ffff8000001ff0000 T arch_intr_dispatch\n")
        errors = self.audit()
        self.assertTrue(any("arch_intr_dispatch" in e for e in errors))

    def test_weak_backend_definition_fails(self):
        self.stage_x86(nm_text=X86_NM.replace(
            "ffff80000013cd80 T arch_intr_dispatch",
            "ffff80000013cd80 W arch_intr_dispatch"))
        errors = self.audit()
        self.assertTrue(any("arch_intr_dispatch" in e for e in errors))


# ────────────────────────────────────────────────────────────────────
# Indirect-form triples: expected / wrong target / unresolvable.
# ────────────────────────────────────────────────────────────────────


class IntrDispatchAuditDirectCallFormTests(IntrDispatchAuditFixture):
    """aarch64 ``bl <sym>`` — the adapter → decoder/dispatcher edges.

    This class owns the *direct call* form: the aarch64 ``bl`` at
    ``0xFFFF000040097CC8`` (the adapter's decode call).  The x86
    ``movabs`` form lives in ``IntrDispatchAuditMovabsFormTests`` and
    the x86 stub ``leaq`` form in ``IntrDispatchAuditStubLeaqFormTests``.
    """

    def test_expected_target_passes(self):
        self.stage_a64()
        self.assertEqual(self.audit(), [])

    def test_expected_target_is_resolved_to_the_expected_symbol(self):
        # The positive side of the triple: the audit must *resolve* the
        # `bl` to aarch64_intr_decode_sync and report that edge by name
        # and shape — not merely report no violation.
        self.stage_a64()
        errors, notes = self.audit_with_notes()
        self.assertEqual(errors, [])
        self.assertTrue(any("edge aarch64_el1_sync -> "
                            "aarch64_intr_decode_sync (bl)" in n
                            for n in notes), notes)

    def test_wrong_or_unresolvable_target_fails(self):
        """A direct call edge must be rejected when it is wrong or unprovable.

        One subTest per broken call target: the callee resolves to the wrong
        symbol, or it resolves to no symbol at all.
        """
        cases = [
            ('wrong_target_fails', (0xFFFF000040097CC8, "bl\t0xffff000040097990 <aarch64_intr_decode_sync>", "bl\t0xffff000040097a74 <aarch64_intr_decode_irq>"), ("aarch64_intr_decode_sync")),
            ('unresolvable_target_fails', (0xFFFF000040097CC8, "bl\t0xffff000040097990 <aarch64_intr_decode_sync>", "bl\t0xffff000040099999 <not_a_symbol>"), ("unresolvable", "aarch64_el1_sync")),
        ]
        for name, (addr, before, after), needles in cases:
            with self.subTest(case=name):
                self.stage_a64(disasm_text=_mutate(A64_DISASM, addr, before, after))
                errors = self.audit()
                self.assertTrue(_errors_mention(errors, needles), errors)


class IntrDispatchAuditTailBranchFormTests(IntrDispatchAuditFixture):
    """The dispatcher → backend tail branches (``b`` on aarch64).

    This class owns the *tail branch* form: the dispatcher's ``b`` at
    ``0xFFFF00004009411C`` (``b <arch_intr_handle_sync>``).  The
    aarch64 ``bl`` form lives in ``IntrDispatchAuditDirectCallFormTests``.
    """

    def test_expected_target_passes(self):
        self.stage_a64()
        self.assertEqual(self.audit(), [])

    def test_expected_target_is_resolved_to_the_expected_symbol(self):
        # The positive side of the triple: the audit must *resolve* the
        # dispatcher's tail branch to arch_intr_handle_sync and report
        # that edge by name and shape.
        self.stage_a64()
        errors, notes = self.audit_with_notes()
        self.assertEqual(errors, [])
        self.assertTrue(any("edge arch_intr_dispatch -> "
                            "arch_intr_handle_sync (branch)" in n
                            for n in notes), notes)

    def test_wrong_or_unresolvable_target_fails(self):
        """A tail branch edge must be rejected when it is wrong or unprovable.

        One subTest per broken branch target: the callee resolves to the wrong
        symbol, or it resolves to no symbol at all.
        """
        cases = [
            ('wrong_target_fails', (0xFFFF00004009411C, "b\t0xffff000040097004 <arch_intr_handle_sync>", "b\t0xffff000040097108 <arch_intr_handle_irq>"), ("arch_intr_handle_sync")),
            ('unresolvable_target_fails', (0xFFFF00004009411C, "b\t0xffff000040097004 <arch_intr_handle_sync>", "b\t0xffff000040099999 <not_a_symbol>"), ("unresolvable", "arch_intr_dispatch")),
        ]
        for name, (addr, before, after), needles in cases:
            with self.subTest(case=name):
                self.stage_a64(disasm_text=_mutate(A64_DISASM, addr, before, after))
                errors = self.audit()
                self.assertTrue(_errors_mention(errors, needles), errors)


class IntrDispatchAuditMovabsFormTests(IntrDispatchAuditFixture):
    """x86 ``-mcmodel=large``: ``movabs`` absolute address, then an
    indirect ``callq``/``jmpq`` through the loaded register.

    This class owns the *absolute-address indirect* form: the ``movabs``
    at ``0xFFFF80000014D163`` (the thin entry's dispatcher call) and
    the dispatcher call at ``0xFFFF80000014D173``; the call at
    ``0xFFFF80000014D161`` invokes the decoder.
    """

    def test_expected_target_passes(self):
        self.stage_x86()
        self.assertEqual(self.audit(), [])

    def test_expected_target_is_resolved_to_the_expected_symbol(self):
        # The positive side of the triple: the `movabs` immediate must
        # resolve through the ELF symbol table to arch_intr_dispatch,
        # and the audit must report that edge by name and shape.
        self.stage_x86()
        errors, notes = self.audit_with_notes()
        self.assertEqual(errors, [])
        self.assertTrue(any("edge do_page_fault -> arch_intr_dispatch "
                            "(movabs + indirect call, resolved via nm)" in n
                            for n in notes), notes)

    def test_wrong_unresolvable_or_unknown_target_fails(self):
        """The absolute-address indirect form must be rejected.

        One subTest per broken form: the immediate resolves to the wrong
        symbol, it resolves to no symbol at all, or the indirect call has no
        tracked immediate source and the edge is unprovable.
        """
        cases = [
            ('wrong_target_fails', (0xFFFF80000014D163, "# imm = 0xFFFF80000013CD80", "# imm = 0xFFFF800000149B10"), ("do_page_fault", "arch_intr_dispatch")),
            ('unresolvable_target_fails', (0xFFFF80000014D163, "# imm = 0xFFFF80000013CD80", "# imm = 0xFFFF800000199999"), ("edge do_page_fault: call edge cannot be resolved")),
            ('unknown_indirect_form_is_not_a_pass', (0xFFFF80000014D161, "callq\t*%rax", "callq\t*%r13"), ("do_page_fault")),
        ]
        for name, (addr, before, after), needles in cases:
            with self.subTest(case=name):
                self.stage_x86(disasm_text=_mutate(X86_DISASM, addr, before, after))
                errors = self.audit()
                self.assertTrue(_errors_mention(errors, needles), errors)


class IntrDispatchAuditStubLeaqFormTests(IntrDispatchAuditFixture):
    """The four stubs' RIP-relative ``leaq do_*`` + ``xchg`` into the
    FUNC slot (Shape A).

    This class owns the *stub* form: the RIP-relative ``leaq`` at
    ``0xFFFF8000001049D7`` (the page_fault stub, after the entry CR2
    snapshot sequence) and the stub's jump to the shared ``error_code``
    frame at ``0xFFFF8000001049E2``.
    """

    def test_expected_target_passes(self):
        self.stage_x86()
        self.assertEqual(self.audit(), [])

    def test_expected_target_is_resolved_to_the_expected_symbol(self):
        # The positive side of the triple: the stub's RIP-relative
        # `leaq` must resolve through the ELF symbol table to
        # do_page_fault, and the audit must report that edge by name.
        self.stage_x86()
        errors, notes = self.audit_with_notes()
        self.assertEqual(errors, [])
        self.assertTrue(any("edge stub page_fault -> do_page_fault "
                            "(leaq rip-rel, resolved through nm)" in n
                            for n in notes), notes)

    def test_wrong_target_fails(self):
        # page_fault's leaq resolves to do_general_protection.
        self.stage_x86(disasm_text=_mutate(
            X86_DISASM, 0xFFFF8000001049D7,
            "# 0xffff80000014d120 <do_page_fault>",
            "# 0xffff80000014bfb0 <do_general_protection>"))
        errors = self.audit()
        self.assertTrue(any("page_fault" in e for e in errors), errors)
        self.assertFalse(any("unresolvable leaq" in e for e in errors), errors)

    def test_broken_stub_leaq_or_frame_transfer_fails(self):
        """The RIP-relative stub form must be rejected.

        One subTest per broken stub: the leaq target resolves to no symbol, the
        leaq carries no target annotation at all, or the stub no longer jumps
        to the shared error-code frame.
        """
        cases = [
            ('unresolvable_target_fails', (0xFFFF8000001049D7, "# 0xffff80000014d120 <do_page_fault>", "# 0xffff800000199998 <not_a_symbol>"), ("edge stub page_fault: an unresolvable leaq target")),
            ('leaq_without_target_annotation_fails', (0xFFFF8000001049D7, "# 0xffff80000014d120 <do_page_fault>", ""), ("edge stub page_fault: an unresolvable leaq target")),
            ('stub_without_error_code_transfer_fails', (0xFFFF8000001049E2, "jmp\t0xffff800000104859 <error_code>", "jmp\t0xffff8000001047f3 <ret_from_intr>"), ("page_fault")),
        ]
        for name, (addr, before, after), needles in cases:
            with self.subTest(case=name):
                self.stage_x86(disasm_text=_mutate(X86_DISASM, addr, before, after))
                errors = self.audit()
                self.assertTrue(_errors_mention(errors, needles), errors)

    def test_resolved_entry_does_not_hide_an_unresolvable_leaq(self):
        self.stage_x86(disasm_text=_mutate(
            X86_DISASM, 0xFFFF8000001049D7,
            "# 0xffff80000014d120 <do_page_fault>",
            "# 0xffff80000014d120 <do_page_fault>\n" + _x86_line(
                0xFFFF8000001049DB, "48 8d 05 00 00 00 00",
                "leaq\t0x0(%rip), %r11 # 0xffff800000199998 <not_a_symbol>")))
        errors, notes = self.audit_with_notes()
        self.assertTrue(any(
            "edge stub page_fault: an unresolvable leaq target" in e
            for e in errors), errors)
        self.assertFalse(any("edge stub page_fault -> do_page_fault (" in n
                             for n in notes), notes)


class IntrDispatchAuditFuncSlotFormTests(IntrDispatchAuditFixture):
    """The common ``error_code`` FUNC slot: loaded into ``%rdx`` from
    the stack slot the stub's ``xchg`` wrote, then ``callq *%rdx``."""

    def test_expected_slot_passes(self):
        self.stage_x86()
        self.assertEqual(self.audit(), [])

    def test_broken_func_slot_load_fails(self):
        """The common error_code FUNC slot must be loaded from the right place.

        One subTest per broken load: the displacement no longer reads the slot
        the stub wrote, or the slot load is gone entirely.
        """
        cases = [
            ('wrong_slot_displacement_fails', (0xFFFF800000104884, "movq\t0x88(%rsp), %rdx", "movq\t0x80(%rsp), %rdx"), ("error_code")),
            ('slot_source_untraceable_fails', (0xFFFF800000104884, "movq\t0x88(%rsp), %rdx", "xorq\t%rdx, %rdx"), ("error_code")),
        ]
        for name, (addr, before, after), needles in cases:
            with self.subTest(case=name):
                self.stage_x86(disasm_text=_mutate(X86_DISASM, addr, before, after))
                errors = self.audit()
                self.assertTrue(_errors_mention(errors, needles), errors)

    def test_broken_task_stack_dispatch_fails(self):
        """The per-task stack dispatch must keep its exact shape.

        One subTest per broken instruction: the IST return path runs pending
        work, the wrong function consumes the selector, the page-fault fixup
        enters ret_from_intr, or the normal page fault bypasses it.
        """
        cases = [
            ('ist_return_cannot_run_pending_work', (0xFFFF8000001048C8, "jmp\t0xffff8000001047f0 <ret_from_exception>", "jmp\t0xffff8000001047f3 <ret_from_intr>"), ("selector")),
            ('wrong_func_consumes_eax_fails', (0xFFFF80000010489E, "leaq\t0x0(%rip), %rcx # 0xffff80000014d120 <do_page_fault>", "leaq\t0x0(%rip), %rcx # 0xffff80000014bfb0 <do_general_protection>"), ("selector")),
            ('pf_fixup_hit_enters_ret_from_intr_fails', (0xFFFF8000001048B2, "je\t0xffff8000001047f0 <ret_from_exception>", "je\t0xffff8000001047f3 <ret_from_intr>"), ("selector")),
            ('normal_pf_bypasses_ret_from_intr_fails', (0xFFFF8000001048B5, "jmp\t0xffff8000001047f3 <ret_from_intr>", "jmp\t0xffff8000001047f0 <ret_from_exception>"), ("selector")),
        ]
        for name, (addr, before, after), needles in cases:
            with self.subTest(case=name):
                self.stage_x86(disasm_text=_mutate(X86_DISASM, addr, before, after))
                self.assertTrue(_errors_mention(self.audit(), needles))

    def test_each_task_stack_path_requires_exact_function_and_branch(self):
        for addr, before, after in (
            (0xFFFF80000010489E, "leaq\t0x0(%rip), %rcx # 0xffff80000014d120 <do_page_fault>", "leaq\t0x0(%rip), %rcx # 0xffff80000015a000 <do_system_call>"),
            (0xFFFF8000001048B9, "leaq\t0x0(%rip), %rcx # 0xffff80000015a000 <do_system_call>", "leaq\t0x0(%rip), %rcx # 0xffff80000014d120 <do_page_fault>"),
            (0xFFFF8000001048A5, "cmpq\t%rcx, 0x88(%rsp)", "cmpq\t%rcx, 0x80(%rsp)"),
            (0xFFFF8000001048AF, "cmpl\t$0x1, %eax", "cmpl\t$0x2, %eax"),
            (0xFFFF8000001048B2, "je\t0xffff8000001047f0 <ret_from_exception>", "je\t0xffff8000001047f3 <ret_from_intr>"),
            (0xFFFF8000001048B5, "jmp\t0xffff8000001047f3 <ret_from_intr>", "jmp\t0xffff8000001047f0 <ret_from_exception>"),
            (0xFFFF8000001048C4, "je\t0xffff8000001047f3 <ret_from_intr>", "je\t0xffff8000001047f0 <ret_from_exception>"),
        ):
            with self.subTest(addr=hex(addr)):
                self.stage_x86(disasm_text=_mutate(X86_DISASM, addr, before, after))
                self.assertTrue(any("selector" in e for e in self.audit()))


# ────────────────────────────────────────────────────────────────────
# The M4 formal EL0 user task: vector slots, low-EL routing, the
# formal entry points and the probe/test symbol exclusion.
# ────────────────────────────────────────────────────────────────────


class IntrDispatchAuditEl0UserTaskTests(IntrDispatchAuditFixture):
    """The lower-EL (EL0) side of the production aarch64 image.

    This class owns the M4 wiring: the ``+0x400`` / ``+0x480`` vector
    slots, the low-EL routing chain (``el0_sync_entry`` →
    ``aarch64_el0_sync_route`` → ``arch_intr_dispatch`` →
    ``arch_intr_handle_sync`` → ``aarch64_user_task_sync`` and
    ``el0_irq_entry`` → ``aarch64_el0_irq`` → ``arch_intr_dispatch``),
    the three formal entry points and the exclusion of the legacy
    probe / test-only / embedded-test-ELF symbols.
    """

    def test_expected_world_passes(self):
        self.stage_a64()
        self.assertEqual(self.audit(), [])

    def test_el0_wiring_is_resolved_to_the_expected_symbols(self):
        # The positive side: the audit must *resolve* every new edge to
        # its expected symbol and report it by name and shape — not
        # merely report no violation.
        self.stage_a64()
        errors, notes = self.audit_with_notes()
        self.assertEqual(errors, [])
        for expected in ("vector slot +0x400 -> el0_sync_entry",
                         "vector slot +0x480 -> el0_irq_entry",
                         "edge el0_sync_entry -> aarch64_el0_sync_route (bl)",
                         "edge el0_irq_entry -> aarch64_el0_irq (bl)",
                         "edge aarch64_el0_sync_route -> "
                         "arch_intr_dispatch (bl)",
                         "edge arch_intr_handle_sync -> "
                         "aarch64_user_task_sync (bl)",
                         "edge aarch64_el0_irq -> arch_intr_dispatch (bl)",
                         "formal EL0 entry aarch64_user_image_load",
                         "formal EL0 entry aarch64_user_task_spawn",
                         "formal EL0 entry aarch64_pt_root_unpublish_local"):
            self.assertTrue(any(expected in n for n in notes),
                            (expected, notes))

    def test_el0_wiring_mutations_are_reported(self):
        """Every broken EL0 edge must be reported by the audit.

        One subTest per broken edge:

        * the +0x400 / +0x480 vector slots point at the wrong entry;
        * the low-EL sync route and the IRQ adapter skip the common
          dispatcher, and the sync backend loses the formal user-task
          handler;
        * the sync recovery, the copy fixup, the native SVC, the shared
          syscall dispatch and the anonymous-VM edges are gone;
        * the VM fault no longer reaches the COW handler, and the
          unprivileged copy label sits on the wrong instruction.
        """
        cases = [
            ('el0_vector_slot_branches_to_wrong_entry_fails', (0xFFFF0000400A3400, "b\t0xffff0000400a3b00 <el0_sync_entry>", "b\t0xffff0000400a3800 <el1_irq_entry>"), ("+0x400", "el0_sync_entry")),
            ('el0_irq_vector_slot_branches_to_wrong_entry_fails', (0xFFFF0000400A3480, "b\t0xffff0000400a3a00 <el0_irq_entry>", "b\t0xffff0000400a3900 <el1_sync_entry>"), ("+0x480", "el0_irq_entry")),
            ('el0_sync_entry_routes_to_the_wrong_handler_fails', (0xFFFF0000400A3B68, "bl\t0xffff0000400a3d00 <aarch64_el0_sync_route>", "bl\t0xffff0000400a3e00 <aarch64_user_task_sync>"), ("el0_sync_entry", "aarch64_el0_sync_route")),
            ('el0_sync_route_bypassing_the_dispatcher_fails', (0xFFFF0000400A3D5C, "bl\t0xffff000040094104 <arch_intr_dispatch>", "bl\t0xffff0000400a2bd0 <aarch64_el1_sync_fatal>"), ("aarch64_el0_sync_route", "arch_intr_dispatch")),
            ('sync_backend_missing_the_user_task_handler_fails', (0xFFFF0000400970FC, "bl\t0xffff0000400a3e00 <aarch64_user_task_sync>", "bl\t0xffff0000400a2bd0 <aarch64_el1_sync_fatal>"), ("arch_intr_handle_sync", "aarch64_user_task_sync")),
            ('el0_irq_adapter_bypassing_the_dispatcher_fails', (0xFFFF0000400A3C30, "bl\t0xffff000040094104 <arch_intr_dispatch>", "bl\t0xffff0000400a2ba4 <arch_intr_bad_event>"), ("aarch64_el0_irq", "arch_intr_dispatch")),
            ('sync_recovery_edge_missing_fails', (0xFFFF0000400A3964, "b\t0xffff0000400a3864 <restore_pt_regs>", "b\t0xffff0000400a3a00 <el0_irq_entry>"), ("el1_sync_entry", "restore_pt_regs")),
            ('copy_fixup_edge_missing_fails', (0xFFFF000040097CB0, "bl\t0xffff0000400970c0 <aarch64_uaccess_fixup>", "bl\t0xffff000040097990 <aarch64_intr_decode_sync>"), ("aarch64_el1_sync", "aarch64_uaccess_fixup")),
            ('native_syscall_edge_missing_fails', (0xFFFF0000400A3E48, "b\t0xffff000040097200 <aarch64_user_syscall>", "b\t0xffff0000400a2bd0 <aarch64_el1_sync_fatal>"), ("aarch64_user_task_sync", "aarch64_user_syscall")),
            ('shared_syscall_dispatch_edge_missing_fails', (0xFFFF000040097230, "bl\t0xffff000040097300 <syscall_dispatch>", "bl\t0xffff000040097380 <syscall_has_handler>"), ("aarch64_user_syscall", "syscall_dispatch")),
            ('vm_adapter_edge_missing_fails', (0xFFFF000040097684, "b\t0xffff000040097640 <arch_syscall_user_vm>", "b\t0xffff000040097200 <aarch64_user_syscall>"), ("sys_mm_dispatch", "arch_syscall_user_vm")),
            ('demand_fault_edge_missing_fails', (0xFFFF0000400A3E38, "bl\t0xffff000040097600 <aarch64_user_vm_fault>", "bl\t0xffff000040097990 <aarch64_intr_decode_sync>"), ("aarch64_user_task_sync", "aarch64_user_vm_fault")),
            ('aarch64_user_vm_fault_to_cow_edge_missing_fails', (0xFFFF000040097604, "bl\t0xffff000040097720 <user_vm_cow_fault>", "ret"), ("aarch64_user_vm_fault", "user_vm_cow_fault")),
            ('sys_native_fork_edge_missing_fails', (0xFFFF0000400976A4, "bl\t0xffff0000400976e0 <sched_fork>", "ret"), ("sys_native_fork", "sched_fork")),
            ('copy_prepare_to_cow_edge_missing_fails', (0xFFFF000040097764, "bl\t0xffff0000400977a0 <arch_user_vm_replace_cow>", "ret"), ("user_vm_prepare_copy", "arch_user_vm_replace_cow")),
            ('copy_label_on_the_wrong_instruction_fails', (0xFFFF000040097480, "ldtrb\tw3, [x1]", "ldrb\tw3, [x1]"), ("aarch64_uaccess_load", "LDTRB")),
        ]
        for name, (addr, before, after), needles in cases:
            with self.subTest(case=name):
                self.stage_a64(disasm_text=_mutate(A64_DISASM, addr, before, after))
                errors = self.audit()
                self.assertTrue(_errors_mention(errors, needles), errors)

    def test_production_image_symbol_leaks_are_reported(self):
        """No test-only symbol may survive in a production image.

        One subTest per leaked symbol: the legacy probe entry points, the
        acceptance-only test hooks, the embedded test ELF and a duplicated
        formal entry.
        """
        cases = [
            ('probe_symbol_in_the_production_image_fails', "ffff0000400a5000 T aarch64_el0_enter\n", ("probe leak", "aarch64_el0_enter")),
            ('test_only_hook_in_the_production_image_fails', "ffff0000400a5200 T aarch64_user_task_test_pid\n", ("test symbol leak", "aarch64_user_task_test_pid")),
            ('embedded_test_elf_in_the_production_image_fails', "ffff0000400a5100 D _binary_aarch64_el0_elf_start\n", ("embedded test ELF leak", "_binary_aarch64_el0_elf_start")),
            ('duplicate_formal_user_task_entry_fails', "ffff0000400a5300 T aarch64_user_task_spawn\n", ("formal EL0 entry", "aarch64_user_task_spawn")),
            ('vm_test_hook_leak_fails', "ffff0000400a5600 T aarch64_user_vm_test_fault\n", ("test symbol leak", "aarch64_user_vm_test_fault")),
            ('probe_copy_wrapper_leak_fails', "ffff0000400a5400 T aarch64_copy_from_user\n", ("probe leak", "aarch64_copy_from_user")),
            ('copy_test_hook_leak_fails', "ffff0000400a5500 T aarch64_uaccess_test_copy\n", ("test symbol leak", "aarch64_uaccess_test_copy")),
            ('fork_cow_test_hook_leak_fails', "ffff0000400a5800 T aarch64_user_fork_cow_test_fault\n", ("test symbol leak", "aarch64_user_fork_cow_test_fault")),
        ]
        for name, nm, needles in cases:
            with self.subTest(case=name):
                self.stage_a64(nm_text=A64_NM + nm)
                errors = self.audit()
                self.assertTrue(_errors_mention(errors, needles), errors)

    def test_production_font_blob_is_not_a_test_elf_leak(self):
        # The production font blob is an embedded binary, but it is NOT
        # a test ELF: it must not trip the exclusion rule.
        self.stage_a64(nm_text=A64_NM +
                       "ffff0000400c0738 D _binary_kernel_font_psf_start\n")
        self.assertEqual(self.audit(), [])

    def test_missing_formal_symbols_are_reported(self):
        """A missing formal symbol must be reported by name.

        One subTest per missing symbol: the formal user-task spawn and the
        unprivileged load label.
        """
        cases = [
            ('missing_formal_user_task_entry_fails', "ffff0000400a4000 T aarch64_user_task_spawn\n", ("formal EL0 entry", "aarch64_user_task_spawn")),
            ('missing_formal_copy_symbol_fails', "ffff000040097480 T aarch64_uaccess_load\n", ("formal uaccess", "aarch64_uaccess_load")),
        ]
        for name, removed, needles in cases:
            with self.subTest(case=name):
                self.stage_a64(nm_text=A64_NM.replace(removed, ""))
                errors = self.audit()
                self.assertTrue(_errors_mention(errors, needles), errors)

    def test_formal_copy_and_syscall_wiring_is_resolved(self):
        # The positive side of the new edges: the recovery path, the
        # copy fixup, the native SVC entry and the shared table must all
        # be resolved by name and reported with their shape.
        self.stage_a64()
        errors, notes = self.audit_with_notes()
        self.assertEqual(errors, [])
        for expected in (
                "edge el1_sync_entry -> restore_pt_regs (branch)",
                "edge aarch64_el1_sync -> aarch64_uaccess_fixup (bl)",
                "edge aarch64_user_task_sync -> aarch64_user_syscall "
                "(call/tail)",
                "edge aarch64_user_syscall -> syscall_dispatch (call/tail)",
                "formal uaccess aarch64_uaccess_load",
                "formal uaccess aarch64_uaccess_fault"):
            self.assertTrue(any(expected in n for n in notes),
                            (expected, notes))

    def test_vm_wiring_is_resolved(self):
        self.stage_a64(
            nm_text=A64_NM
            + "ffff0000400a5700 T do_futex_wait\n"
            + "ffff0000400a5740 T do_futex_wake\n"
        )
        errors, notes = self.audit_with_notes()
        self.assertEqual(errors, [])
        for expected in (
                "edge sys_mm_dispatch -> arch_syscall_user_vm (call/tail)",
                "edge aarch64_user_task_sync -> aarch64_user_vm_fault "
                "(call/tail)"):
            self.assertTrue(any(expected in n for n in notes),
                            (expected, notes))


# ────────────────────────────────────────────────────────────────────
# Scenario fixtures (plan Step 3).
# ────────────────────────────────────────────────────────────────────


class IntrDispatchAuditScenarioTests(IntrDispatchAuditFixture):

    def test_missing_native_edge_fails(self):
        """Every native syscall edge must be present in the image.

        One subTest per removed edge: the pre-phase-1 fatal target is still
        used, the native waitpid, exec, sigreturn or signal-delivery edge is
        gone, or the sched_exec prepare/commit edges are gone.
        """
        cases = [
            ('old_sync_assembly_target_still_in_use_fails', (0xFFFF0000400A3960, "bl\t0xffff000040097ca4 <aarch64_el1_sync>", "bl\t0xffff0000400a2bd0 <aarch64_el1_sync_fatal>"), ("aarch64_el1_sync")),
            ('sys_native_waitpid_missing_do_waitpid_edge_fails', (0xFFFF0000400977C4, "bl\t0xffff000040097800 <do_waitpid>", "nop"), ("do_waitpid")),
            ('sys_native_exec_missing_sched_exec_edge_fails', (0xFFFF000040097824, "bl\t0xffff000040097860 <sched_exec>", "nop"), ("sched_exec")),
            ('sched_exec_missing_arch_exec_prepare_edge_fails', (0xFFFF000040097868, "bl\t0xffff000040097920 <arch_exec_prepare>", "nop"), ("arch_exec_prepare")),
            ('sched_exec_commit_missing_arch_exec_commit_edge_fails', (0xFFFF0000400978a4, "bl\t0xffff000040097960 <arch_exec_commit>", "nop"), ("arch_exec_commit")),
            ('sys_native_sigreturn_missing_arch_syscall_sigreturn_edge_fails', (0xFFFF000040097c44, "bl\t0xffff000040097c80 <arch_syscall_sigreturn>", "nop"), ("arch_syscall_sigreturn")),
            ('aarch64_user_syscall_missing_signal_delivery_edge_fails', (0xFFFF000040097238, "bl\t0xffff0000400a4300 <context_run_return_work>", "nop"), ("aarch64_user_syscall", "context_run_return_work")),
        ]
        for name, (addr, before, after), needles in cases:
            with self.subTest(case=name):
                self.stage_a64(disasm_text=_mutate(A64_DISASM, addr, before, after))
                errors = self.audit()
                self.assertTrue(_errors_mention(errors, needles),
                                errors)

    def test_x86_thin_entry_bypassing_dispatcher_fails(self):
        # do_page_fault calls the private business handler directly.
        self.stage_x86(disasm_text=_mutate(
            X86_DISASM, 0xFFFF80000014D163,
            "# imm = 0xFFFF80000013CD80",
            "# imm = 0xFFFF80000014C100"))
        errors = self.audit()
        self.assertTrue(any("do_page_fault" in e and
                            "arch_intr_dispatch" in e
                            for e in errors), errors)

    def test_second_cr2_read_in_pf_chain_fails(self):
        self.stage_x86(disasm_text=_mutate(
            X86_DISASM, 0xFFFF80000014C110,
            "movq\t%rsi, %rax",
            "movq\t%cr2, %r8\n" +
            _x86_line(0xFFFF80000014C114, "48 89 f0",
                      "movq\t%rsi, %rax")))
        errors = self.audit()
        self.assertTrue(any("CR2" in e or "cr2" in e for e in errors),
                        errors)

    def test_retained_gp_fatal_cr2_read_does_not_fail_the_audit(self):
        # The #GP fatal diagnostic keeps its own CR2 read (x86_handle_
        # general_protection); it is outside the #PF chain and must not
        # count against the single-snapshot rule.  The base world keeps
        # exactly that read — and passes.
        self.stage_x86()
        self.assertIn("movq\t%cr2, %r8",
                      X86_DISASM.split("x86_handle_general_protection>")[1])
        self.assertEqual(self.audit(), [])

    def test_broken_early_chain_fails(self):
        """The early exception chain must stay inside the kernel.

        One subTest per forbidden callee: the stack protector, an ordinary
        logger, an allocator, or an x86 decoder reached from the aarch64
        chain.
        """
        cases = [
            ('aarch64_early_chain_stack_chk_fail_fails', "ffff0000400a1000 T __stack_chk_fail\n", (0xFFFF0000400A2BB4, "msr\tDAIFSet, #0xf", "bl\t0xffff0000400a1000 <__stack_chk_fail>"), ("__stack_chk_fail")),
            ('aarch64_early_chain_ordinary_logger_fails', "ffff0000400a1004 T printk\n", (0xFFFF0000400A2BB4, "msr\tDAIFSet, #0xf", "bl\t0xffff0000400a1004 <printk>"), ("printk")),
            ('aarch64_early_chain_allocation_fails', "ffff0000400a1008 T kmalloc\n", (0xFFFF0000400A2BB4, "msr\tDAIFSet, #0xf", "bl\t0xffff0000400a1008 <kmalloc>"), ("kmalloc")),
            ('cross_isa_dependency_in_chain_fails', "ffff0000400a100c T x86_intr_decode\n", (0xFFFF000040097CC8, "bl\t0xffff000040097990 "
                           "<aarch64_intr_decode_sync>", "bl\t0xffff0000400a100c <x86_intr_decode>"), ("cross-ISA")),
        ]
        for name, nm, (addr, before, after), needles in cases:
            with self.subTest(case=name):
                self.stage_a64(nm_text=A64_NM + nm,
                               disasm_text=_mutate(A64_DISASM, addr, before, after))
                errors = self.audit()
                self.assertTrue(_errors_mention(errors, needles),
                                errors)

    def test_broken_frame_layout_or_gate_slot_fails(self):
        """The frozen aarch64 frame layout and gate slots must not change.

        One subTest per broken shape: the reserved frame size differs, or the
        +0x200 gate slot branches to the wrong entry.
        """
        cases = [
            ('aarch64_frame_layout_change_fails', (0xFFFF0000400A3900, "sub\tsp, sp, #0x110", "sub\tsp, sp, #0x100"), ("frame")),
            ('aarch64_gate_slot_branches_to_wrong_entry_fails', (0xFFFF0000400A3200, "b\t0xffff0000400a3900 <el1_sync_entry>", "b\t0xffff0000400a3800 <el1_irq_entry>"), ("vector")),
        ]
        for name, (addr, before, after), needles in cases:
            with self.subTest(case=name):
                self.stage_a64(disasm_text=_mutate(A64_DISASM, addr, before, after))
                errors = self.audit()
                self.assertTrue(_errors_mention(errors, needles, lower=True), errors)

    def test_aarch64_decimal_immediates_pass(self):
        """LLVM 14 llvm-objdump prints decimal immediates (#272, #-14)."""
        disasm = _mutate(
            A64_DISASM,
            0xFFFF0000400A3900,
            "sub\tsp, sp, #0x110",
            "sub\tsp, sp, #272",
        )
        disasm = _mutate(
            disasm,
            0xFFFF000040097500,
            "mov\tw0, #-0xe       // =-14",
            "mov\tw0, #-14",
        )
        self.stage_a64(disasm_text=disasm)
        self.assertEqual(self.audit(), [])

    def test_missing_symbol_or_misaligned_vectors_fails(self):
        """Every required symbol must be linked at its expected address.

        One subTest per broken symbol table: the vector table is no longer
        2 KiB aligned, or a required syscall helper is not linked at all.
        """
        cases = [
            ('aarch64_vector_alignment_broken_fails', "ffff0000400a3000 T exception_vectors", ("2 KiB", "alignment")),
            ('missing_syscall_prepare_user_write_fails', "ffff0000400975e0 T syscall_prepare_user_write\n", ("syscall_prepare_user_write")),
            ('missing_syscall_strnlen_user_fails', "ffff0000400975f0 T syscall_strnlen_user\n", ("syscall_strnlen_user")),
        ]
        for name, removed, needles in cases:
            with self.subTest(case=name):
                self.stage_a64(nm_text=A64_NM.replace(removed, "ffff0000400a3004 T exception_vectors"))
                errors = self.audit()
                self.assertTrue(_errors_mention(errors, needles, any_of=True), errors)

    def test_cross_isa_symbol_linked_into_aarch64_kernel_fails(self):
        self.stage_a64(nm_text=A64_NM +
                       "ffff0000400a1010 T x86_intr_decode\n")
        errors = self.audit()
        self.assertTrue(any("cross-ISA" in e for e in errors), errors)

    def test_x86_irq_backend_bypassing_common_dispatch_fails(self):
        self.stage_x86(nm_text=X86_NM +
                       "ffff800000105000 T arch_irq_dispatch\n",
                       disasm_text=_mutate(
                           X86_DISASM, 0xFFFF800000149B04,
                           "# imm = 0xFFFF8000001499B8",
                           "# imm = 0xFFFF800000105000"))
        errors = self.audit()
        self.assertTrue(any("arch_intr_handle_irq" in e for e in errors),
                        errors)

    def test_gic_dispatch_called_twice_fails(self):
        self.stage_a64(disasm_text=_mutate(
            A64_DISASM, 0xFFFF0000400971F0,
            "bl\t0xffff0000400a2ba4 <arch_intr_bad_event>",
            "bl\t0xffff0000400978d4 <gic_dev_dispatch>\n" +
            _a64_line(0xFFFF0000400971F4, "94002e6d",
                      "bl\t0xffff0000400a2ba4 <arch_intr_bad_event>")))
        errors = self.audit()
        self.assertTrue(any("gic_dev_dispatch" in e for e in errors),
                        errors)

    def test_gic_direct_eoi_in_backend_fails(self):
        # The backend must own neither IAR nor EOI: a direct register
        # poke through a gic_* helper is a boundary violation.
        self.stage_a64(nm_text=A64_NM +
                       "ffff000040097900 T gic_eoi_irq\n",
                       disasm_text=_mutate(
                           A64_DISASM, 0xFFFF0000400971F0,
                           "bl\t0xffff0000400a2ba4 <arch_intr_bad_event>",
                           "bl\t0xffff000040097900 <gic_eoi_irq>\n" +
                           _a64_line(0xFFFF0000400971F4, "94002e6d",
                                     "bl\t0xffff0000400a2ba4 "
                                     "<arch_intr_bad_event>")))
        errors = self.audit()
        self.assertTrue(any("EOI" in e or "gic_" in e for e in errors),
                        errors)

    def test_unknown_disassembly_format_is_not_a_pass(self):
        # Garbage instructions in a required function: nothing may be
        # judged successful by absence of recognizable patterns.  Every
        # edge of the common dispatcher is replaced by an instruction
        # the parser does not recognise, so no edge can be proven.
        world = X86_DISASM
        for addr in (0xFFFF80000013CD95, 0xFFFF80000013CD9F,
                     0xFFFF80000013CDA1, 0xFFFF80000013CDAB,
                     0xFFFF80000013CDB1, 0xFFFF80000013CDBB):
            world = _garble(world, addr)
        self.stage_x86(disasm_text=world)
        errors = self.audit()
        self.assertTrue(any("arch_intr_dispatch" in e for e in errors),
                        errors)
class IntrDispatchAuditDuplicateEdgeTests(IntrDispatchAuditFixture):
    """A repeated chain edge is legal code — and must stay visible.

    The early-chain check used to print one line per edge occurrence, so a
    function reaching the same callee twice produced two byte-identical
    lines that no reader could tell apart from a tool-side repeat, and a
    duplicated forbidden edge looked like a single vague violation.  The
    chain edges are now grouped and each group carries its multiplicity.
    """

    # arch_intr_bad_event sits on both early chains and reaches two
    # distinct console helpers; repointing the second call at the first
    # turns it into a duplicated edge without disturbing any other proven
    # requirement of the audit.
    A64_PUTS = 0xFFFF0000400A2BBC
    A64_PUTC = 0xFFFF0000400A2BC4
    A64_CALL_PUTS = "bl\t0xffff0000400a0a84 <arch_early_puts>"
    A64_CALL_PUTC = "bl\t0xffff0000400a0a80 <arch_early_putc>"

    # The x86 bad-event path reaches the same helper from two separate
    # movabs-fed call sites; the site address is part of the edge
    # identity, so the two sites stay two edges instead of one.
    X86_SECOND_MOVABS = 0xFFFF8000001499D3
    X86_PUTC_IMM = "0xFFFF800000150AE0"
    X86_PUTS_IMM = "0xFFFF800000150B10"

    def chain_notes(self, notes, fn, target):
        return [n for n in notes if f"chain {fn} -> {target}" in n]

    def test_aarch64_duplicate_edge_is_one_note_with_multiplicity(self):
        self.stage_a64(disasm_text=_mutate(
            A64_DISASM, self.A64_PUTC, self.A64_CALL_PUTC,
            self.A64_CALL_PUTS))
        errors, notes = self.audit_with_notes()
        self.assertEqual(errors, [], errors)
        chain = self.chain_notes(notes, "arch_intr_bad_event",
                                 "arch_early_puts")
        self.assertEqual(len(chain), 1, chain)
        self.assertIn("[x2 edges]", chain[0])

    def test_aarch64_duplicate_forbidden_edge_reports_multiplicity(self):
        self.stage_a64(nm_text=A64_NM + "ffff0000400a5000 T kmalloc\n",
                       disasm_text=_mutate(
                           _mutate(A64_DISASM, self.A64_PUTS,
                                   self.A64_CALL_PUTS,
                                   "bl\t0xffff0000400a5000 <kmalloc>"),
                           self.A64_PUTC, self.A64_CALL_PUTC,
                           "bl\t0xffff0000400a5000 <kmalloc>"))
        errors, notes = self.audit_with_notes()
        self.assertEqual(len(errors), 1, errors)
        self.assertIn("kmalloc", errors[0])
        self.assertIn("[x2 edges]", errors[0])

    def test_x86_duplicate_call_site_is_one_note_with_multiplicity(self):
        self.stage_x86(disasm_text=_mutate(
            X86_DISASM, self.X86_SECOND_MOVABS, self.X86_PUTC_IMM,
            self.X86_PUTS_IMM))
        errors, notes = self.audit_with_notes()
        self.assertEqual(errors, [], errors)
        chain = self.chain_notes(notes, "arch_intr_bad_event",
                                 "arch_early_puts")
        self.assertEqual(len(chain), 1, chain)
        self.assertIn("[x2 edges]", chain[0])

    def test_single_edge_note_carries_no_multiplicity_marker(self):
        self.stage_a64()
        errors, notes = self.audit_with_notes()
        self.assertEqual(errors, [], errors)
        chain = self.chain_notes(notes, "arch_intr_bad_event",
                                 "arch_early_puts")
        self.assertEqual(len(chain), 1, chain)
        self.assertNotIn("[x", chain[0])


class InstalledSurfaceTests(IntrDispatchAuditFixture):

    def check_mutation(self, name, transform, fragment):
        from qemutests.intr_dispatch_audit import SymbolTable, parse_objdump, _audit_x86
        blocks, order = parse_objdump(X86_DISASM)
        transform(blocks[name])
        errors = []
        _audit_x86(SymbolTable.parse(X86_NM), blocks, order, ROOT, errors, [])
        self.assertTrue(any(fragment in e for e in errors), errors)

    def test_every_installed_stub_required(self):
        for name in SYNC_NAMES + [f"IRQ{i}_interrupt" for i in range(24)] + ["lapic_timer_stub", "_intr_stub_tlb", "_intr_stub_resched", "lapic_spurious_stub"]:
            with self.subTest(name=name):
                self.check_mutation(name, lambda b: b.clear(), name)

    def test_broken_gate_or_nmi_argument_fails(self):
        """A broken gate descriptor or NMI argument must be reported.

        One subTest per mutated instruction: the NMI stub no longer passes a
        zero argument, the installed gate carries the wrong type, or the gate
        points at the wrong IST.
        """
        cases = [
            ('bad_nmi_zero_argument', "nmi", lambda b: setattr(next(i for i in b if i.text == "movq $0x0, %rsi"), "text", "movq $0x1, %rsi"), "NMI"),
            ('real_gate_type_wrong', "sys_vector_install", lambda b: setattr(next(i for i in b if i.text == "addq $0xee00, %rcx"), "text", "addq $0x8f00, %rcx"), "gate ELF"),
            ('real_gate_ist_wrong', "sys_vector_install", lambda b: setattr(next(i for i in b if i.text == "movl $0x3, %ecx"), "text", "movl $0x1, %ecx"), "gate ELF"),
        ]
        for name, block, transform, fragment in cases:
            with self.subTest(case=name):
                self.check_mutation(block, transform, fragment)

    def test_extra_or_clobbering_instruction_fails(self):
        """An inserted instruction must not survive in a stub.

        One subTest per inserted instruction: the double-fault frame grows a
        dummy push, the IRQ or NMI argument is clobbered, the FUNC slot is
        zeroed before the call, or the NMI and sync stubs transfer one extra
        register.
        """
        cases = [
            ('hardware_error_frame_must_not_add_dummy', "double_fault", lambda b: b.insert(0, Instr(0, "pushq $0x0")), "double_fault"),
            ('irq_argument_clobber_fails', "IRQ0_interrupt", lambda b: b.insert(-1, Instr(0, "movq $0x21, %rsi")), "IRQ0_interrupt"),
            ('nmi_zero_clobber_fails', "nmi", lambda b: b.insert(-2, Instr(0, "movq $0x1, %rsi")), "NMI"),
            ('func_slot_clobbered_before_call_fails', "error_code", lambda b: b.insert(-2, Instr(0, "xorq %rdx, %rdx")), "error_code"),
            ('nmi_extra_transfer_forbidden', "nmi", lambda b: b.insert(-1, Instr(0, "callq 0xffff8000001499b8 <arch_intr_bad_event>")), "NMI"),
            ('sync_extra_transfer_forbidden', "debug", lambda b: b.insert(-1, Instr(0, "callq 0xffff8000001499b8 <arch_intr_bad_event>")), "debug"),
        ]
        for name, block, transform, fragment in cases:
            with self.subTest(case=name):
                from qemutests.intr_dispatch_audit import Instr
                self.check_mutation(block, transform, fragment)

    def test_rewritten_stub_instruction_fails(self):
        """A rewritten stub instruction must be reported.

        One subTest per rewritten instruction: the IRQ stub calls the wrong
        family, the timer stub calls the wrong target, the spurious stub
        returns through ret_from_intr or acknowledges the interrupt itself, or
        the installed gate target no longer resolves.
        """
        cases = [
            ('wrong_irq_family', "IRQ23_interrupt", lambda b: setattr(b[-1], "text", "jmp 0xffff8000001499b8 <arch_intr_bad_event>"), "IRQ23_interrupt"),
            ('wrong_timer_target', "lapic_timer_stub", lambda b: setattr(b[-2], "text", "callq 0xffff8000001499b8 <arch_intr_bad_event>"), "lapic_timer_stub"),
            ('spurious_ret_from_intr_forbidden', "lapic_spurious_stub", lambda b: setattr(b[-1], "text", "jmp 0xffff8000001047f3 <ret_from_intr>"), "lapic_spurious_stub"),
            ('spurious_eoi_forbidden', "x86_handle_spurious_irq", lambda b: setattr(b[-1], "text", "callq 0xffff8000001499b8 <arch_intr_bad_event>"), "spurious"),
            ('real_gate_target_unresolved', "sys_vector_install", lambda b: setattr(b[0], "text", "movabsq $0x999, %rdx"), "gate ELF"),
        ]
        for name, block, transform, fragment in cases:
            with self.subTest(case=name):
                self.check_mutation(block, transform, fragment)

    def test_spurious_incomplete_save(self):
        self.check_mutation("lapic_spurious_stub", lambda b: b.pop(10), "lapic_spurious_stub")

    def test_spurious_incomplete_restore(self):
        self.check_mutation("RESTORE_ALL", lambda b: b.pop(5), "restore")

    def test_spurious_wrong_restore_order_fails(self):
        self.check_mutation("lapic_spurious_stub", lambda b: b.insert(-4, b.pop(-2)), "lapic_spurious_stub")

    def test_irq_backend_ack_ownership_fails(self):
        from qemutests.intr_dispatch_audit import Instr
        self.check_mutation("arch_intr_handle_irq", lambda b: b.append(Instr(0, "callq 0x" + next(line.split()[0] for line in X86_NM.splitlines() if line.endswith(" T lapic_eoi")) + " <lapic_eoi>")), "ACK")

    def test_indirect_target_write_effects(self):
        from qemutests.intr_dispatch_audit import Instr, SymbolTable, x86_edges
        table = SymbolTable.parse("100 T target\n")
        mutations = [("rax", text) for text in ("popq %rax", "negq %rax", "movb $0x0, %al", "movb $0x0, %ah", "mulq %rbx", "xchgq %rax, %rbx", "mystery %rbx")]
        mutations += [("r8", "movl $0x0, %r8d")]
        for reg, text in mutations:
            with self.subTest(instruction=text):
                code = [Instr(0, f"movabsq $0x100, %{reg}"), Instr(1, text), Instr(2, f"callq *%{reg}")]
                self.assertIn(None, {e.target for e in x86_edges(code, table) if e.kind == "call"})

    def test_unrelated_register_writes_preserve_target(self):
        from qemutests.intr_dispatch_audit import Instr, SymbolTable, x86_edges
        table = SymbolTable.parse("100 T target\n")
        for text in ("popq %rbx", "negq %rbx", "movb $0x0, %bl", "movl $0x0, %r8d"):
            with self.subTest(instruction=text):
                code = [Instr(0, "movabsq $0x100, %rax"), Instr(1, text), Instr(2, "callq *%rax")]
                self.assertEqual({e.target for e in x86_edges(code, table) if e.kind == "call"}, {"target"})

    def test_func_slot_alias_clobber_fails(self):
        from qemutests.intr_dispatch_audit import Instr
        for text in ("xorl %edx, %edx", "movb $0x0, %dl", "popq %rdx", "mulq %rax"):
            with self.subTest(instruction=text):
                self.check_mutation("error_code", lambda b: b.insert(-2, Instr(0, text)), "error_code")

    def test_frame_argument_must_survive_to_transfer(self):
        from qemutests.intr_dispatch_audit import Instr
        for name in ("IRQ0_interrupt", "lapic_timer_stub", "lapic_spurious_stub", "_intr_stub_tlb", "nmi", "error_code"):
            for text in ("xorq %rdi, %rdi", "xorl %edi, %edi", "movb $0x0, %dil", "negq %rdi"):
                with self.subTest(stub=name, instruction=text):
                    def corrupt(block):
                        setup = next(i for i, ins in enumerate(block) if ins.text == "movq %rsp, %rdi")
                        block.insert(setup+1, Instr(0, text))
                    self.check_mutation(name, corrupt, "NMI" if name == "nmi" else name)

    def test_vector_and_error_argument_alias_clobbers(self):
        from qemutests.intr_dispatch_audit import Instr
        for name in ("IRQ0_interrupt", "nmi", "error_code"):
            for text in ("xorl %esi, %esi", "movb $0x1, %sil", "negq %rsi"):
                with self.subTest(stub=name, instruction=text):
                    def corrupt(block):
                        call = next(i for i, ins in enumerate(block) if ins.text.startswith(("call", "jmp")))
                        block.insert(call, Instr(0, "movl $0x1, %esi" if name == "nmi" and text == "xorl %esi, %esi" else text))
                    self.check_mutation(name, corrupt, "NMI" if name == "nmi" else name)

    def test_shared_tail_join_resolves_both_routes(self):
        from qemutests.intr_dispatch_audit import Instr, SymbolTable, x86_edges
        table = SymbolTable.parse("100 T alpha\n200 T beta\n")
        code = [Instr(0,"jne 0x4 <route+0x4>"), Instr(1,"movabsq $0x100, %rax"), Instr(2,"jmp 0x5 <route+0x5>"), Instr(4,"movabsq $0x200, %rax"), Instr(5,"jmpq *%rax")]
        self.assertEqual({e.target for e in x86_edges(code,table) if e.kind == "jmp"}, {"alpha","beta"})
        code[3].text = "movabsq $0x999, %rax"
        self.assertIn(None, {e.target for e in x86_edges(code,table) if e.kind == "jmp"})

    def test_real_gate_installer_omitted(self):
        self.check_mutation("arch_irq_install", lambda b: b.clear(), "gate ELF")

    def test_production_repeated_gate_ist_descriptors(self):
        # Runs the real header's unprivileged descriptor writer with optimized
        # code. A missing read/write RCX operand silently drops repeated ISTs.
        # Vector 14 is installed with set_intr_gate_raw (interrupt gate) in
        # production; set_trap_gate keeps its own 0x8f encoding and is
        # checked separately below.
        source = '#include <arch/x86_64/gate.h>\nstruct gate_struct IDT_Table[256];\nint main(void) {\n'
        for vector in SYNC_VECTORS:
            setter = "set_system_intr_gate" if vector in (3,4,5) else "set_intr_gate_raw"
            ist = 3 if vector == 8 else 0 if vector == 14 else 1
            source += f'{setter}({vector}, {ist}, (void *)(0x123456789abcdef0UL + {vector}));\n'
        for vector in SYNC_VECTORS:
            ist = 3 if vector == 8 else 0 if vector == 14 else 1
            attr = 0xee if vector in (3,4,5) else 0x8e
            source += f'if ((IDT_Table[{vector}].x[4] & 7) != {ist} || IDT_Table[{vector}].x[5] != {attr}) return {vector+1};\n'
        # set_trap_gate's own encoding (0x8f trap type) is API-level, not
        # tied to any installed vector anymore.
        source += 'set_trap_gate(14, 0, (void *)0xfeedfacefeedfaceUL);\n'
        source += 'if (IDT_Table[14].x[5] != 0x8f || (IDT_Table[14].x[4] & 7) != 0) return 200;\n'
        source += 'return 0; }\n'
        cfile, binary = self.tmp / "gates.c", self.tmp / "gates"
        cfile.write_text(source)
        compiled = subprocess.run(["clang", "-O2", "-I", str(ROOT / "kernel/include"), str(cfile), "-o", str(binary)], capture_output=True, text=True)
        self.assertEqual(compiled.returncode, 0, compiled.stderr)
        result = subprocess.run([str(binary)], capture_output=True)
        self.assertEqual(result.returncode, 0, f"production descriptor mismatch at vector {result.returncode-1}")

    def test_spurious_restore_segment_write_missing(self):
        self.check_mutation("RESTORE_ALL", lambda b: b.__setitem__(slice(None), [i for i in b if i.text != "movq %rax, %ds"]), "restore")

    def test_gate_dpl_ist_and_type(self):
        # The installed gate manifest is judged from the production IMAGE:
        # a descriptor with the wrong DPL, the wrong type or a missing
        # vector must be reported from the disassembly alone.
        cases = {
            "dpl": _mutate(X86_DISASM, 0xFFFF800000211E07,
                           "addq\t$0x8e00, %rcx", "addq\t$0xee00, %rcx"),
            "missing_vector": _drop_gate_install(X86_DISASM),
        }
        for name, world in cases.items():
            with self.subTest(case=name):
                self.stage_x86(disasm_text=world)
                errors = self.audit()
                self.assertTrue(any("gate" in e for e in errors),
                                f"{name}: {errors}")

    def test_restore_alias_at_wrong_address(self):
        bad_x86_nm = X86_NM.replace(
            f"{next(int(l.split()[0], 16) for l in X86_NM.splitlines() if l.endswith(' T arch_context_restore_frame')):x} T arch_context_restore_frame",
            "ffff8000002fff00 T arch_context_restore_frame",
        )
        self.stage_x86(nm_text=bad_x86_nm)
        self.assertTrue(
            any("arch_context_restore_frame" in e for e in self.audit()),
            "x86 restore alias at wrong address must fail",
        )

        bad_a64_nm = A64_NM.replace(
            "ffff0000400a3864 T arch_context_restore_frame",
            "ffff0000400a3868 T arch_context_restore_frame",
        )
        self.stage_a64(nm_text=bad_a64_nm)
        self.assertTrue(
            any("arch_context_restore_frame" in e for e in self.audit()),
            "aarch64 restore alias at wrong address must fail",
        )

    def test_broken_aarch64_el0_restore_fails(self):
        """The aarch64 EL0 restore path must keep its exact shape.

        One subTest per broken disassembly: the first restore no longer
        installs the stack pointer, the IRQ restore branches to the wrong
        target, the sync restore uses the wrong condition, the restore frame
        loses a GPR pair, or the IRQ path runs the deferred work before the
        dispatcher or before the VM leave.
        """
        cases = [
            ('el0_first_restore_without_installing_sp', "ffff0000400a38b8: 9100001f     \tmov\tsp, x0\n", "", ("aarch64_el0_restore"), "aarch64_el0_restore without 'mov sp, x0' must fail"),
            ('el0_irq_wrong_restore_target', "ffff0000400a3a64: 17ffffa0     \tb\t0xffff0000400a3864 <arch_context_restore_frame>", "ffff0000400a3a64: 17ffffa0     \tb\t0xffff0000400a38b8 <aarch64_el0_restore>", ("el0_irq_entry"), "el0_irq_entry branching to wrong restore target must fail"),
            ('el0_sync_wrong_restore_condition', "ffff0000400a3b6c: 35ffefc0     \tcbnz\tw0, 0xffff0000400a3864 <arch_context_restore_frame>", "ffff0000400a3b6c: 34ffefc0     \tcbz\tw0, 0xffff0000400a3864 <arch_context_restore_frame>", ("el0_sync_entry"), "el0_sync_entry with cbz instead of cbnz must fail"),
            ('aarch64_restore_frame_with_missing_gpr', "ffff0000400a3890: a94a57f4     \tldp\tx20, x21, [sp, #0xa0]\n", "", ("restore"), "aarch64 restore frame missing GPR ldp must fail"),
            ('el0_irq_work_before_dispatch', "ffff0000400a3c30: 97ffe506     \tbl\t0xffff000040094104 <arch_intr_dispatch>\n"
            "ffff0000400a3c34: 940001fb     \tbl\t0xffff0000400a4420 <aarch64_vm_irq_leave>\n"
            "ffff0000400a3c38: 2a1f03e1     \tmov\tw1, wzr\n"
            "ffff0000400a3c3c: aa1303e0     \tmov\tx0, x19\n"
            "ffff0000400a3c40: 940001b0     \tbl\t0xffff0000400a4300 <context_run_return_work>", "ffff0000400a3c30: 2a1f03e1     \tmov\tw1, wzr\n"
            "ffff0000400a3c34: aa1303e0     \tmov\tx0, x19\n"
            "ffff0000400a3c38: 940001b0     \tbl\t0xffff0000400a4300 <context_run_return_work>\n"
            "ffff0000400a3c3c: 97ffe506     \tbl\t0xffff000040094104 <arch_intr_dispatch>\n"
            "ffff0000400a3c40: 940001fb     \tbl\t0xffff0000400a4420 <aarch64_vm_irq_leave>", ("aarch64_el0_irq"), None),
            ('el0_irq_work_before_vm_leave', "ffff0000400a3c34: 940001fb     \tbl\t0xffff0000400a4420 <aarch64_vm_irq_leave>\n"
            "ffff0000400a3c38: 2a1f03e1     \tmov\tw1, wzr\n"
            "ffff0000400a3c3c: aa1303e0     \tmov\tx0, x19\n"
            "ffff0000400a3c40: 940001b0     \tbl\t0xffff0000400a4300 <context_run_return_work>", "ffff0000400a3c34: 2a1f03e1     \tmov\tw1, wzr\n"
            "ffff0000400a3c38: aa1303e0     \tmov\tx0, x19\n"
            "ffff0000400a3c3c: 940001b0     \tbl\t0xffff0000400a4300 <context_run_return_work>\n"
            "ffff0000400a3c40: 940001fb     \tbl\t0xffff0000400a4420 <aarch64_vm_irq_leave>", ("aarch64_el0_irq"), None),
        ]
        for name, old, new, needles, msg in cases:
            with self.subTest(case=name):
                self.stage_a64(disasm_text=A64_DISASM.replace(old, new))
                self.assertTrue(
                    _errors_mention(self.audit(), needles),
                    "aarch64_el0_restore without 'mov sp, x0' must fail",
                )

    def test_return_work_binding_types(self):
        # x86_64: deferred must be T (not W); required hooks must be T (not W)
        for sym, from_t, to_t in (
            ("arch_context_run_deferred_work", "T", "W"),
            ("arch_context_reschedule_return", "T", "W"),
            ("arch_context_deliver_return_signals", "T", "W"),
            ("arch_do_signal_delivery", "T", "W"),
        ):
            with self.subTest(arch="x86_64", sym=sym):
                bad_nm = X86_NM.replace(f" {from_t} {sym}\n", f" {to_t} {sym}\n")
                self.assertNotEqual(bad_nm, X86_NM)
                self.stage_x86(nm_text=bad_nm)
                self.assertTrue(any(sym in e for e in self.audit()))

        # aarch64: deferred and required hooks must all be T (not W)
        for sym, from_t, to_t in (
            ("arch_context_run_deferred_work", "T", "W"),
            ("arch_context_reschedule_return", "T", "W"),
            ("arch_context_deliver_return_signals", "T", "W"),
            ("arch_do_signal_delivery", "T", "W"),
        ):
            with self.subTest(arch="aarch64", sym=sym):
                bad_nm = A64_NM.replace(f" {from_t} {sym}\n", f" {to_t} {sym}\n")
                self.assertNotEqual(bad_nm, A64_NM)
                self.stage_a64(nm_text=bad_nm)
                self.assertTrue(any(sym in e for e in self.audit()))

    def test_return_work_orchestrator_signal_edge_missing(self):
        from qemutests.intr_dispatch_audit import Instr
        self.check_mutation(
            "context_run_return_work",
            lambda b: b.__setitem__(slice(None), [i for i in b if "arch_context_deliver_return_signals" not in i.text]),
            "arch_context_deliver_return_signals",
        )

        bad_a64 = A64_DISASM.replace(
            "ffff0000400a4308: 9400002e     \tbl\t0xffff0000400a43c0 <arch_context_deliver_return_signals>\n",
            "",
        )
        self.stage_a64(disasm_text=bad_a64)
        self.assertTrue(any("arch_context_deliver_return_signals" in e for e in self.audit()))

    def test_aarch64_return_signal_hook_missing_delivery_edge(self):
        bad_a64 = A64_DISASM.replace(
            "ffff0000400a43c0: 97ffd640     \tbl\t0xffff000040097cc0 <arch_do_signal_delivery>\n",
            "",
        )
        self.assertNotEqual(bad_a64, A64_DISASM)
        self.stage_a64(disasm_text=bad_a64)
        self.assertTrue(any("arch_do_signal_delivery" in e for e in self.audit()))

    def test_x86_ret_from_intr_adapter_mutations(self):
        from qemutests.intr_dispatch_audit import Instr
        # Missing cld
        self.check_mutation(
            "ret_from_intr",
            lambda b: b.__setitem__(slice(None), [i for i in b if i.text != "cld"]),
            "ret_from_intr",
        )
        # Missing RSP restore
        self.check_mutation(
            "ret_from_intr",
            lambda b: b.__setitem__(slice(None), [i for i in b if i.text != "movq %rbx, %rsp"]),
            "ret_from_intr",
        )
        # Wrong ESI (1 instead of 0)
        self.check_mutation(
            "ret_from_intr",
            lambda b: b.__setitem__(slice(None), [
                Instr(i.addr, "movl $0x1, %esi") if "%esi" in i.text else i
                for i in b
            ]),
            "ret_from_intr",
        )
        # Wrong RDI
        self.check_mutation(
            "ret_from_intr",
            lambda b: b.__setitem__(slice(None), [
                Instr(i.addr, "movq $0x0, %rdi") if "%rdi" in i.text else i
                for i in b
            ]),
            "ret_from_intr",
        )
        # Forbidden cli / sti
        for op in ("cli", "sti"):
            with self.subTest(op=op):
                self.check_mutation(
                    "ret_from_intr",
                    lambda b, op=op: b.insert(1, Instr(0, op)),
                    "ret_from_intr",
                )

    def test_x86_syscall_wrong_return_mode_fails(self):
        from qemutests.intr_dispatch_audit import Instr
        self.check_mutation(
            "do_system_call",
            lambda b: b.__setitem__(slice(None), [
                Instr(i.addr, "movl $0x0, %esi") if "%esi" in i.text else i
                for i in b
            ]),
            "do_system_call",
        )

    def test_aarch64_el0_irq_tail_and_mode_mutations(self):
        # Missing context_run_return_work call
        bad_missing = A64_DISASM.replace(
            "ffff0000400a3c40: 940001b0     \tbl\t0xffff0000400a4300 <context_run_return_work>\n",
            "",
        )
        self.stage_a64(disasm_text=bad_missing)
        self.assertTrue(any("aarch64_el0_irq" in e for e in self.audit()))

        # Wrong mode (1 instead of 0)
        bad_mode = A64_DISASM.replace(
            "ffff0000400a3c38: 2a1f03e1     \tmov\tw1, wzr",
            "ffff0000400a3c38: 52800021     \tmov\tw1, #0x1",
        )
        self.stage_a64(disasm_text=bad_mode)
        self.assertTrue(any("aarch64_el0_irq" in e for e in self.audit()))

    def test_aarch64_signal_only_callers_wrong_mode_fails(self):
        for label, addr, line in (
            ("aarch64_user_first_entry", 0xFFFF0000400A4200, "ffff0000400a4200: 52800021     \tmov\tw1, #0x1"),
            ("aarch64_user_syscall", 0xFFFF000040097234, "ffff000040097234: 52800021     \tmov\tw1, #0x1"),
            ("aarch64_user_task_sync", 0xFFFF0000400A3E40, "ffff0000400a3e40: 52800021     \tmov\tw1, #0x1"),
        ):
            with self.subTest(caller=label):
                bad = A64_DISASM.replace(line, f"{addr:x}: 2a1f03e1     \tmov\tw1, wzr")
                self.assertNotEqual(bad, A64_DISASM)
                self.stage_a64(disasm_text=bad)
                self.assertTrue(any(label in e for e in self.audit()))




# ────────────────────────────────────────────────────────────────────
# The AP start order is judged from the production IMAGE.
#
# NMI ignores IF, so the NMI route may only be unmasked once the
# descriptor tables are installed.  The synthetic worlds below are the
# shape the compiler emits for that path: the fixture proves the check
# reads the ORDER out of the instruction stream, not out of a source.
# ────────────────────────────────────────────────────────────────────

_AP_INIT_NM = (
    "ffff80000017f570 T arch_smp_ap_cpu_init\n"
    "ffff80000016f7a0 T lapic_configure_nmi\n"
)

_AP_LINT_SETUP = (
    (0xFFFF80000017F5F3, "movl\t$0xf0, %edi"),
    (0xFFFF80000017F5F8, "movl\t$0x1ff, %esi"),
    (0xFFFF80000017F5FD, "callq\t*%r13"),
    (0xFFFF80000017F613, "movl\t$0x80, %edi"),
    (0xFFFF80000017F618, "xorl\t%esi, %esi"),
    (0xFFFF80000017F61D, "callq\t*%r13"),
)

_AP_NMI_CALL = (
    (0xFFFF80000017F7E5, "movabsq\t$-0x7fffffe90860, %rax # imm = 0xFFFF80000016F7A0"),
    (0xFFFF80000017F7EF, "callq\t*%rax"),
)

_AP_TABLES = (
    (0xFFFF80000017F736, "lgdtq\t-0x3a(%rbp)"),
    (0xFFFF80000017F74E, "lidtq\t-0x3a(%rbp)"),
    (0xFFFF80000017F7E2, "ltrw\t%ax"),
)


def _ap_world(lines_spec) -> str:
    """One synthetic AP start path in the production objdump layout."""
    out = ["ffff80000017f570 <arch_smp_ap_cpu_init>:"]
    for addr, text in lines_spec:
        out.append(_x86_line(addr, "90", text))
    return "\n".join(out) + "\n"


class ApInitOrderTests(unittest.TestCase):
    """The AP start order comes from the production image."""

    def _audit(self, lines_spec):
        from qemutests.intr_dispatch_audit import (
            SymbolTable, parse_objdump, _audit_x86_ap_init_order)
        symtab = SymbolTable.parse(_AP_INIT_NM)
        blocks, _order = parse_objdump(_ap_world(lines_spec))
        errors, notes = [], []
        _audit_x86_ap_init_order(symtab, blocks, errors, notes)
        return errors, notes

    def test_descriptor_tables_are_installed_before_the_nmi_route(self):
        errors, notes = self._audit(_AP_LINT_SETUP + _AP_TABLES + _AP_NMI_CALL)
        self.assertEqual(errors, [])
        self.assertTrue(any("AP start path installs" in n for n in notes),
                        notes)

    def test_nmi_route_unmasked_before_the_idt_is_reported(self):
        errors, _notes = self._audit(_AP_LINT_SETUP + _AP_NMI_CALL + _AP_TABLES)
        self.assertTrue(any("out of order" in e for e in errors), errors)

    def test_missing_descriptor_load_is_reported(self):
        errors, _notes = self._audit(_AP_LINT_SETUP + _AP_NMI_CALL)
        self.assertTrue(any("is missing" in e for e in errors), errors)

if __name__ == "__main__":
    unittest.main()
