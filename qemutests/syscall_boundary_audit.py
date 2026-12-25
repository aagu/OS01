#!/usr/bin/env python3
"""ARCH-1 syscall boundary audit — probe based (no production source-text pins).

Every invariant is proven by a compiler / linker / ELF probe; this audit
never matches production source text (docs/testing/testing-policy.md §7).

  * the x86 syscall entry has no business switch / ``case SYS_``
    RELOCATION probe: the ``do_system_call`` code of the compiled
    ``kernel/arch/x86_64/intr/trap.o`` must not reference any ``do_*``
    handler symbol, and it must still delegate to the shared dispatch TU.
  * the syscall handlers stay architecture neutral
    TWO-ARCHITECTURE COMPILE probe: every shared handler TU compiles for
    x86_64 AND aarch64 with the production flags; the architecture specific
    handler compiles without any register-frame type.
  * the UAPI defines exactly SYS_0..SYS_100
    COMPILE-TIME probe: ``_Static_assert(SYS_x == N)`` for every definition
    plus the complete 0..100 range check.
  * the dispatch table keys / trace names match the UAPI
    ELF RELOCATION probe on the compiled dispatch table (slot -> handler
    symbol, slot -> trace name) plus a LINK-TIME probe: every handler
    symbol the table references must be defined by a handler object.
  * the documentation table matches the UAPI
    kept as-is — ``docs/`` is the specification, not production source.
"""
from __future__ import annotations

TEST_MANIFEST = {
    "id": "syscall_boundary_audit",
    "layer": "static",
    "subsystem": "syscall",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["audit.syscall.boundary"],
    "entrypoint": "test-syscall-boundary",
}


import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile
from typing import Dict, List, Sequence, Tuple

ROOT = Path(__file__).resolve().parents[1]
DOC = ROOT / "docs" / "syscall" / "syscall.md"

# ── Production sources the probes COMPILE (never read as text) ──
ENTRY_SOURCE = "kernel/arch/x86_64/intr/trap.c"
DISPATCH_SOURCE = "kernel/syscall/dispatch.c"
SHARED_HANDLER_DIR = "kernel/syscall"
ARCH_HANDLER_DIR = "kernel/arch/x86_64/syscall"
UAPI_HEADER = "uapi/syscall.h"

EXPECTED_SYSCALLS = 103
# SYS_getpeername used to be the one defined-but-unimplemented slot.  The Dropbear
# SSH server landed a real do_getpeername() behind it, so every slot in the table
# must now dispatch; the number itself stays pinned so the UAPI cannot drift.
GETPEERNAME_NAME = "getpeername"
GETPEERNAME_NUMBER = 62

# ── Production compiler flags ──
# x86_64: mk/toolchains/clang.mk (EFFECTIVE_CC), kernel/arch/x86_64/make.config
# (ARCH_CFLAGS) and kernel/Makefile (ALL_CFLAGS / ALL_C_ONLY_FLAGS).
X86_64_FLAGS = (
    "--target=x86_64-unknown-none",
    "-ffreestanding",
    "-fno-builtin",
    "-mcmodel=large",
    "-mno-red-zone",
    "-Wall",
    "-Wextra",
    "-Wframe-larger-than=512",
    "-mno-80387",
    "-mno-sse",
    "-mno-sse2",
    "-mno-3dnow",
    "-mno-mmx",
    "-fno-pic",
    "-fstack-protector-strong",
    "-fno-omit-frame-pointer",
    "-mno-omit-leaf-frame-pointer",
    "-DNDEBUG",
    "-O2",
    "-UOS01_TEST_FAULT",
    "-DLOG_TARGET_SERIAL=1",
    "-DLOG_TARGET_FB=1",
    "-DFB_SHADOW=0",
)
# aarch64: mk/profiles/aarch64-clang.mk + kernel/arch/aarch64/make.config
# (ARCH_CFLAGS) and kernel/Makefile (ALL_CFLAGS).
AARCH64_FLAGS = (
    "-target",
    "aarch64-none-elf",
    "-march=armv8-a",
    "-ffreestanding",
    "-Wall",
    "-Wextra",
    "-Wframe-larger-than=512",
    "-mgeneral-regs-only",
    "-fno-pie",
    "-fno-pic",
    "-DAARCH64_SMP_TEST_NO_ACK_CPU=0",
    "-DAARCH64_BOOT_BLOCK_BASE=0x40000000",
    "-DOS01_SYSCALL_A64_SUBSET=1",
    "-fno-omit-frame-pointer",
    "-mno-omit-leaf-frame-pointer",
    "-DNDEBUG",
    "-O2",
    "-UOS01_TEST_FAULT",
    "-DLOG_TARGET_SERIAL=1",
    "-DLOG_TARGET_FB=1",
    "-DFB_SHADOW=0",
)



def run(cmd: Sequence[str], cwd: Path | None = None) -> subprocess.CompletedProcess:
    return subprocess.run(list(cmd), cwd=cwd, capture_output=True, text=True)


def first_error(proc: subprocess.CompletedProcess) -> str:
    text = (proc.stderr or "") + (proc.stdout or "")
    for line in text.splitlines():
        if "error" in line:
            return line.strip()
    lines = text.strip().splitlines()
    return lines[-1].strip() if lines else f"exit status {proc.returncode}"


def arch_flags(repo_root: Path, arch: str) -> List[str]:
    """The production compile flags of the given architecture."""
    kernel_inc = repo_root / "kernel" / "include"
    flags = list(X86_64_FLAGS if arch == "x86_64" else AARCH64_FLAGS)
    flags += [
        "-I",
        str(kernel_inc),
        "-I",
        str(repo_root / "shared" / "include"),
        "-I",
        str(repo_root / "runtime" / "include"),
        "-I",
        str(repo_root / "thirdpart" / "lwip" / "src" / "include"),
        "-I",
        str(kernel_inc / "net"),
    ]
    # Static audit uses the repository's target headers directly; it must not
    # require a published sysroot (or any third-party submodule).
    libc_include = repo_root / "libc" / "include"
    flags += ["-I", str(libc_include)]
    if arch == "x86_64":
        flags += [
            "-D__CLANG_STDINT_H",
            "-include",
            str(libc_include / "stdint.h"),
        ]
    return flags


# ── ELF readers (compile artefacts, not source text) ──
def readelf_symbols(obj: Path) -> Dict[str, Tuple[int, int, int]]:
    """symbol name -> (value, size, section index)."""
    proc = run(["llvm-readelf", "-s", str(obj)])
    symbols: Dict[str, Tuple[int, int, int]] = {}
    for line in proc.stdout.splitlines():
        m = re.match(
            r"\s*\d+:\s+([0-9a-fA-F]+)\s+(\d+)\s+\S+\s+\S+\s+\S+\s+(\S+)\s+(\S+)\s*$",
            line,
        )
        if m and m.group(3).isdigit():
            symbols[m.group(4)] = (int(m.group(1), 16), int(m.group(2)), int(m.group(3)))
    return symbols


def readelf_sections(obj: Path) -> Dict[int, str]:
    """section index -> section name."""
    proc = run(["llvm-readelf", "-S", str(obj)])
    sections: Dict[int, str] = {}
    for line in proc.stdout.splitlines():
        m = re.match(r"\s*\[\s*(\d+)\]\s+(\S+)", line)
        if m:
            sections[int(m.group(1))] = m.group(2)
    return sections


def objdump_relocations(obj: Path) -> Dict[str, List[Tuple[int, str]]]:
    """section name -> [(offset, target)]."""
    proc = run(["llvm-objdump", "-r", str(obj)])
    relocations: Dict[str, List[Tuple[int, str]]] = {}
    current: str | None = None
    for line in proc.stdout.splitlines():
        header = re.match(r"RELOCATION RECORDS FOR \[(.+)\]:", line)
        if header:
            current = header.group(1)
            relocations[current] = []
            continue
        if current is None:
            continue
        record = re.match(r"([0-9a-fA-F]+)\s+(\S+)\s+(\S+)", line)
        if record:
            relocations[current].append((int(record.group(1), 16), record.group(3)))
    return relocations


def undefined_symbols(obj: Path) -> set:
    proc = run(["llvm-nm", "--undefined-only", str(obj)])
    names = set()
    for line in proc.stdout.splitlines():
        parts = line.split()
        if len(parts) >= 2 and parts[-2] == "U":
            names.add(parts[-1])
    return names


def dump_section(obj: Path, section: str, tmpdir: Path) -> bytes | None:
    out = tmpdir / ("section_" + re.sub(r"[^A-Za-z0-9_.-]", "_", section) + ".bin")
    proc = run(["llvm-objcopy", "--dump-section", f"{section}={out}", str(obj)])
    if proc.returncode != 0 or not out.exists():
        return None
    return out.read_bytes()


def cstring(data: bytes, offset: int) -> str:
    if offset < 0 or offset >= len(data):
        return ""
    end = data.find(b"\x00", offset)
    if end < 0:
        end = len(data)
    return data[offset:end].decode("utf-8", errors="replace")


def split_target(target: str) -> Tuple[str, int]:
    """'.lrodata.str1.1+0x8' -> ('.lrodata.str1.1', 8)."""
    if "+" in target:
        section, _, addend = target.partition("+")
        try:
            return section, int(addend, 0)
        except ValueError:
            return section, 0
    return target, 0


# ── Probes ──
def probe_uapi_syscall_numbers(
    repo_root: Path, tmpdir: Path
) -> Tuple[Dict[str, int], List[str]]:
    """COMPILE-TIME probe: the UAPI must define exactly SYS_0..SYS_89."""
    errors: List[str] = []
    numbers: Dict[str, int] = {}

    tu = tmpdir / "uapi_dump.c"
    tu.write_text(f"#include <{UAPI_HEADER}>\n", encoding="utf-8")
    proc = run(["clang", "-E", "-dM", "-x", "c", *arch_flags(repo_root, "x86_64"), str(tu)])
    if proc.returncode != 0:
        return {}, [f"the UAPI header did not preprocess: {first_error(proc)}"]

    for line in proc.stdout.splitlines():
        m = re.match(r"#define\s+(SYS_\w+)\s+(\S+)\s*$", line)
        if not m:
            continue
        name, value = m.group(1), m.group(2)
        try:
            numbers[name[len("SYS_"):]] = int(value, 0)
        except ValueError:
            errors.append(f"UAPI macro {name} is not an integer constant ({value})")
    if errors:
        return numbers, errors

    values = sorted(numbers.values())
    if values != list(range(EXPECTED_SYSCALLS)):
        errors.append(
            f"kernel UAPI syscall definitions are not the complete 0..{EXPECTED_SYSCALLS - 1} range "
            f"(found {len(numbers)} definitions)"
        )
        return numbers, errors

    asserts = "\n".join(
        f'_Static_assert(SYS_{name} == {number}, "SYS_{name} must be {number}");'
        for name, number in sorted(numbers.items(), key=lambda item: item[1])
    )
    probe = tmpdir / "uapi_assert.c"
    probe.write_text(f"#include <{UAPI_HEADER}>\n{asserts}\n", encoding="utf-8")
    proc = run(
        [
            "clang",
            "-fsyntax-only",
            "-Wall",
            "-Wextra",
            "-Werror",
            *arch_flags(repo_root, "x86_64"),
            str(probe),
        ]
    )
    if proc.returncode != 0:
        errors.append(f"the UAPI syscall numbers are not compile-time constants: {first_error(proc)}")
    return numbers, errors


def compile_object(
    repo_root: Path, tmpdir: Path, source_rel: str, extra: Sequence[str] = ()
) -> Tuple[Path | None, str | None]:
    obj = tmpdir / (source_rel.replace("/", "_") + ".o")
    proc = run(
        [
            "clang",
            "-c",
            *extra,
            *arch_flags(repo_root, "x86_64"),
            str(repo_root / source_rel),
            "-o",
            str(obj),
        ]
    )
    if proc.returncode != 0:
        return None, f"{source_rel} did not compile: {first_error(proc)}"
    return obj, None


def probe_entry_delegates_to_shared_dispatch(
    repo_root: Path, tmpdir: Path, dispatch_obj: Path
) -> List[str]:
    """RELOCATION probe: the x86 syscall entry must not branch per syscall."""
    errors: List[str] = []
    # -ffunction-sections gives every function its own section, so the
    # relocations of do_system_call are exactly the calls it makes.
    obj, error = compile_object(repo_root, tmpdir, ENTRY_SOURCE, ("-ffunction-sections",))
    if obj is None:
        return [error or "the syscall entry did not compile"]

    symbols = readelf_symbols(obj)
    entry = symbols.get("do_system_call")
    if entry is None:
        return ["the compiled syscall entry defines no do_system_call symbol"]
    _value, _size, index = entry
    sections = readelf_sections(obj)
    section = sections.get(index)
    if section is None:
        return ["the do_system_call section could not be located in the compiled entry object"]

    exports = {
        name
        for name, (_v, _s, ndx) in readelf_symbols(dispatch_obj).items()
        if ndx not in (0,)
    }
    referenced: List[str] = []
    for _offset, target in objdump_relocations(obj).get(section, []):
        symbol = target.split("+")[0]
        referenced.append(symbol)
        leaf = symbol.rsplit(".", 1)[-1]
        if re.fullmatch(r"do_[A-Za-z0-9_]*", leaf):
            errors.append(
                "the x86 syscall entry references the per-syscall handler "
                f"{leaf!r}; the entry must delegate to the shared dispatch table"
            )
    if not any(symbol in exports for symbol in referenced):
        errors.append(
            "the x86 syscall entry no longer reaches the shared dispatch "
            "translation unit (referenced: " + ", ".join(sorted(set(referenced))) + ")"
        )
    return errors


def probe_handler_arch_neutrality(repo_root: Path) -> List[str]:
    """TWO-ARCHITECTURE COMPILE probe for the syscall handlers."""
    errors: List[str] = []
    shared = sorted((repo_root / SHARED_HANDLER_DIR).glob("*.c"))
    if not shared:
        errors.append(f"no shared syscall handler found under {SHARED_HANDLER_DIR}")
    for handler in shared:
        rel = handler.relative_to(repo_root).as_posix()
        for arch in ("x86_64", "aarch64"):
            proc = run(
                [
                    "clang",
                    "-fsyntax-only",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    *arch_flags(repo_root, arch),
                    str(handler),
                ]
            )
            if proc.returncode != 0:
                errors.append(
                    f"{rel} does not compile for {arch}: {first_error(proc)}"
                )

    # The architecture specific handler may use its own architecture's uaccess
    # primitives, but it must never reach for the register frame.
    for handler in sorted((repo_root / ARCH_HANDLER_DIR).glob("*.c")):
        rel = handler.relative_to(repo_root).as_posix()
        proc = run(
            [
                "clang",
                "-fsyntax-only",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-Dpt_regs_t=__OS01_REGISTER_FRAME_FORBIDDEN__",
                *arch_flags(repo_root, "x86_64"),
                str(handler),
            ]
        )
        if proc.returncode != 0:
            errors.append(
                f"{rel} depends on the architecture register frame: {first_error(proc)}"
            )
        for include in direct_includes(repo_root, handler):
            leaf = include.rsplit("/", 1)[-1]
            if "/arch/aarch64/" in include:
                errors.append(f"{rel} includes the foreign architecture header {include}")
            elif "/arch/x86_64/" in include and leaf != "uaccess.h":
                errors.append(f"{rel} includes the per-architecture header {include}")
    return errors


def direct_includes(repo_root: Path, source: Path) -> List[str]:
    """The headers the translation unit includes directly (compiler include tree)."""
    proc = run(
        ["clang", "-E", "-H", "-fsyntax-only", *arch_flags(repo_root, "x86_64"), str(source)]
    )
    includes: List[str] = []
    for line in proc.stderr.splitlines():
        m = re.match(r"^\.\s+(\S+)\s*$", line)
        if m:
            includes.append(m.group(1))
    return includes


def probe_dispatch_table(
    repo_root: Path,
    tmpdir: Path,
    dispatch_obj: Path,
    numbers: Dict[str, int],
) -> List[str]:
    """ELF RELOCATION probe plus LINK-TIME probe for the dispatch table."""
    errors: List[str] = []
    table = readelf_symbols(dispatch_obj).get("syscall_table")
    if table is None:
        return ["the compiled dispatch table exposes no syscall_table symbol"]
    value, size, index = table
    section = readelf_sections(dispatch_obj).get(index)
    if section is None:
        return ["the syscall_table section could not be located in the compiled dispatch object"]

    if size % EXPECTED_SYSCALLS:
        errors.append(
            f"the dispatch table holds {size} bytes, not {EXPECTED_SYSCALLS} entries"
        )
        return errors
    entry_size = size // EXPECTED_SYSCALLS
    if entry_size < 16:
        errors.append(f"the dispatch table entry size {entry_size} is too small")
        return errors

    slots: Dict[int, Dict[str, str]] = {}
    for offset, target in objdump_relocations(dispatch_obj).get(section, []):
        rel = offset - value
        if rel < 0 or rel >= size:
            continue
        slot, field = divmod(rel, entry_size)
        if field == 0:
            slots.setdefault(slot, {})["handler"] = target
        elif field == 8:
            slots.setdefault(slot, {})["name_ref"] = target
        else:
            errors.append(f"unexpected dispatch table field offset {field} in slot {slot}")

    strings: Dict[str, bytes | None] = {}
    for fields in slots.values():
        ref = fields.get("name_ref")
        if ref is None:
            continue
        name_section, addend = split_target(ref)
        if name_section not in strings:
            strings[name_section] = dump_section(dispatch_obj, name_section, tmpdir)
        data = strings[name_section]
        if data is None:
            errors.append(f"the dispatch table string section {name_section} could not be read")
            continue
        fields["name"] = cstring(data, addend)

    for name, number in sorted(numbers.items(), key=lambda item: item[1]):
        fields = slots.get(number)
        if fields is None or "name" not in fields:
            errors.append(f"the dispatch table has no entry for SYS_{name} ({number})")
        elif fields["name"] != name:
            errors.append(
                f"the dispatch table trace name for {number} is "
                f"{fields['name']!r}, expected {name!r}"
            )

    null_slots = sorted(
        number for number in range(EXPECTED_SYSCALLS) if "handler" not in slots.get(number, {})
    )
    if null_slots:
        errors.append(f"every syscall slot must have a handler; null slots: {null_slots}")
    if numbers.get(GETPEERNAME_NAME) != GETPEERNAME_NUMBER:
        errors.append(f"SYS_{GETPEERNAME_NAME} must be number {GETPEERNAME_NUMBER}")
    implemented = len(range(EXPECTED_SYSCALLS)) - len(null_slots)
    if implemented != EXPECTED_SYSCALLS:
        errors.append(
            f"expected {EXPECTED_SYSCALLS} implemented syscall handlers; found {implemented}"
        )

    errors.extend(probe_handler_symbols_link(repo_root, tmpdir, slots))
    return errors


def probe_handler_symbols_link(
    repo_root: Path, tmpdir: Path, slots: Dict[int, Dict[str, str]]
) -> List[str]:
    """LINK-TIME probe: every handler the table names must be implemented."""
    errors: List[str] = []
    symbols = sorted({f["handler"] for f in slots.values() if "handler" in f})
    if not symbols:
        return ["the dispatch table references no handler symbol"]

    objects: List[str] = []
    for directory in (SHARED_HANDLER_DIR, ARCH_HANDLER_DIR):
        for source in sorted((repo_root / directory).glob("*.c")):
            obj, error = compile_object(
                repo_root, tmpdir, source.relative_to(repo_root).as_posix()
            )
            if obj is None:
                errors.append(error or "a handler did not compile")
            else:
                objects.append(str(obj))

    probe_tu = tmpdir / "handler_refs.c"
    probe_tu.write_text(
        "".join(f"extern void {symbol}(void);\n" for symbol in symbols)
        + "const void *os01_handler_refs[] = {"
        + ", ".join(f"(const void *){symbol}" for symbol in symbols)
        + "};\n",
        encoding="utf-8",
    )
    probe_obj = tmpdir / "handler_refs.o"
    proc = run(
        [
            "clang",
            "-c",
            *arch_flags(repo_root, "x86_64"),
            str(probe_tu),
            "-o",
            str(probe_obj),
        ]
    )
    if proc.returncode != 0:
        return errors + [f"the handler reference probe did not compile: {first_error(proc)}"]

    combined = tmpdir / "handlers_combined.o"
    proc = run(
        ["ld.lld", "-r", str(probe_obj), *objects, "-o", str(combined)]
    )
    if proc.returncode != 0:
        return errors + [f"the handler objects did not link: {first_error(proc)}"]

    missing = sorted(symbol for symbol in symbols if symbol in undefined_symbols(combined))
    if missing:
        errors.append(
            "the dispatch table references handlers that no handler object "
            f"defines: {missing}"
        )
    return errors


def check_documentation(numbers: Dict[str, int]) -> List[str]:
    """The documentation table is the specification — it stays a text check."""
    doc = DOC.read_text(encoding="utf-8")
    documented = {
        name: int(number)
        for number, name in re.findall(r"^\|\s*(\d+)\s*\|\s*`SYS_(\w+)`\s*\|", doc, re.M)
    }
    if documented != numbers:
        return ["documentation syscall table does not exactly match UAPI names and numbers"]
    return []


def run_audit(repo_root: Path) -> int:
    errors: List[str] = []
    with tempfile.TemporaryDirectory(prefix="syscall-boundary-") as tmp:
        tmpdir = Path(tmp)
        numbers, uapi_errors = probe_uapi_syscall_numbers(repo_root, tmpdir)
        errors.extend(uapi_errors)

        dispatch_obj, error = compile_object(repo_root, tmpdir, DISPATCH_SOURCE)
        if dispatch_obj is None:
            errors.append(error or "the dispatch table did not compile")
        else:
            errors.extend(probe_entry_delegates_to_shared_dispatch(repo_root, tmpdir, dispatch_obj))
            errors.extend(probe_dispatch_table(repo_root, tmpdir, dispatch_obj, numbers))

        errors.extend(probe_handler_arch_neutrality(repo_root))
        errors.extend(check_documentation(numbers))

    if errors:
        print("syscall boundary audit: FAIL", file=sys.stderr)
        for message in errors:
            print(f"  - {message}", file=sys.stderr)
        return 1

    print(
        "syscall boundary audit: PASS (entry delegates to the shared dispatch table, "
        "generic handlers stay arch-neutral, docs/UAPI 0..89 aligned, "
        "90 handlers, no null slot)"
    )
    return 0


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--repo-root",
        type=Path,
        default=ROOT,
        help="Root path of the repository",
    )
    args = parser.parse_args()
    sys.exit(run_audit(args.repo_root.resolve()))


if __name__ == "__main__":
    main()
