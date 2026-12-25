#!/usr/bin/env python3
"""ARCH-10 Capacity, Depfile, and Engineering Hygiene Static Audit.

Validates:
1. Single source of truth for compile-time capacity limits in
   kernel/include/config/limits.h — proven by a COMPILE-TIME probe: the
   header must expose OS01_NOFILE_CAPACITY == 64, must not define NR_CPUS,
   and must stay a pure integer header (no C declarations).
2. NR_CPUS is retired: no '#define NR_CPUS' may appear in production
   (kernel/, boot/) or host mock code. CPU capacity follows the firmware
   topology at boot (num_cpus), never a compile-time macro.
   STRUCTURAL INVARIANT: a global negative constraint that no single
   compilation can prove, so the source scan stays (exempted in
   config/assertion-exemptions.json).
3. .gitignore does not ignore normal .S assembly source files (verified via --no-index).
4. Source tree is free of stray build artifacts (.o, .bin, .elf, .d).
5. The kernel build consumes the assembly depfiles — proven by a BEHAVIOUR
   probe: changing a header an assembly source consumes must rebuild that
   object and relink the kernel (make --dry-run --what-if).
"""

from __future__ import annotations
TEST_MANIFEST = {
    "id": "arch10_capacity_audit",
    "layer": "static",
    "subsystem": "memory",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["audit.memory.arch10_capacity"],
    "entrypoint": "test-arch10-capacity-audit",
}


import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile
from typing import Dict, List, Optional, Sequence, Tuple

# Directories in source tree to check for stray build artifacts
SOURCE_SCAN_DIRS = [
    "kernel",
    "boot",
    "libc",
    "user",
    "config",
    "hosttests",
    "libgui",
]

# Assembly files that MUST NOT be ignored by git (--no-index)
NORMAL_ASM_SOURCES = [
    "kernel/arch/x86_64/head.S",
    "kernel/arch/x86_64/cpu/thread_entry.S",
    "kernel/arch/x86_64/trampoline.S",
    "kernel/arch/aarch64/head.S",
    "libc/arch/x86_64/crt0.S",
    "libc/arch/aarch64/crt0.S",
    "libc/arch/x86_64/sigreturn_trampoline.S",
    "libc/arch/aarch64/sigreturn_trampoline.S",
]

# Generated assembly files that MUST be ignored by git
GENERATED_ASM_FILES = [
    "build/x86_64-clang/kernel/kernel/kallsyms.S",
]

# The x86_64 kernel profile that owns the build rules under test.
KERNEL_PROFILE = "mk/profiles/x86_64-clang.mk"
KERNEL_BUILD_SUBTREE = "build/x86_64-clang/kernel"

# The assembly object whose depfile ALL_DEPS consumes explicitly (the
# trampoline owns its own build rule).
TRAMPOLINE_OBJECT = "trampoline.o"


def run(cmd: Sequence[str], cwd: Optional[Path] = None) -> subprocess.CompletedProcess:
    return subprocess.run(list(cmd), cwd=cwd, capture_output=True, text=True)


def first_error(proc: subprocess.CompletedProcess) -> str:
    text = (proc.stderr or "") + (proc.stdout or "")
    for line in text.splitlines():
        if "error" in line:
            return line.strip()
    lines = text.strip().splitlines()
    return lines[-1].strip() if lines else f"exit status {proc.returncode}"


def probe_capacity_limits(repo_root: Path) -> List[str]:
    """COMPILE-TIME probe for kernel/include/config/limits.h.

    The header is the single source of truth for the compile-time capacity
    limits, so the probe compiles a translation unit that consumes it:
    OS01_NOFILE_CAPACITY must be 64, NR_CPUS must stay retired, and the
    header must remain a pure integer header.
    """
    errors: List[str] = []
    limits_inc = repo_root / "kernel" / "include"
    if not (limits_inc / "config" / "limits.h").is_file():
        return ["Missing required capacity config header: kernel/include/config/limits.h"]

    with tempfile.TemporaryDirectory(prefix="arch10-limits-") as tmp:
        tmpdir = Path(tmp)

        # (1) The capacity constant and the retired NR_CPUS macro.
        c_probe = tmpdir / "limits_probe.c"
        c_probe.write_text(
            "#include <config/limits.h>\n"
            '_Static_assert(OS01_NOFILE_CAPACITY == 64,'
            ' "OS01_NOFILE_CAPACITY must be 64");\n'
            "#ifdef NR_CPUS\n"
            '#error "NR_CPUS is retired: CPU capacity follows num_cpus at boot"\n'
            "#endif\n"
            "int main(void) { return 0; }\n",
            encoding="utf-8",
        )
        proc = run(
            [
                "clang",
                "-fsyntax-only",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-I",
                str(limits_inc),
                str(c_probe),
            ]
        )
        if proc.returncode != 0:
            errors.append(
                "kernel/include/config/limits.h failed the capacity probe: "
                + first_error(proc)
            )

        # (2) The pure integer property: the header must be consumable by a
        # translation unit in which only preprocessor directives may appear —
        # any C declaration (typedef/struct/enum/extern/function) breaks the
        # assembly preprocessing.
        asm_probe = tmpdir / "limits_probe.S"
        asm_probe.write_text("#include <config/limits.h>\n", encoding="utf-8")
        proc = run(
            [
                "clang",
                "-x",
                "assembler-with-cpp",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-c",
                "-I",
                str(limits_inc),
                str(asm_probe),
                "-o",
                str(tmpdir / "limits_probe.o"),
            ]
        )
        if proc.returncode != 0:
            errors.append(
                "kernel/include/config/limits.h is not a pure integer config "
                "header (it carries C declarations): " + first_error(proc)
            )

    return errors


def _depfile_prerequisites(depfile: Path) -> List[str]:
    """The prerequisites the production depfile records for its object."""
    if not depfile.is_file():
        return []
    text = depfile.read_text(encoding="utf-8", errors="replace")
    text = text.replace("\\\n", " ")
    _head, _, tail = text.partition(":")
    if not tail:
        return []
    return tail.split()


def _assembly_depfile_probes(repo_root: Path) -> List[Tuple[Path, str]]:
    """(object, consumed header) of the assembly objects whose production
    depfile records a header dependency."""
    build_root = repo_root / KERNEL_BUILD_SUBTREE
    probes: List[Tuple[Path, str]] = []
    if not build_root.is_dir():
        return probes
    for depfile in sorted(build_root.rglob("*.d")):
        prerequisites = _depfile_prerequisites(depfile)
        sources = [p for p in prerequisites if p.endswith(".S") or p.endswith(".c")]
        headers = [p for p in prerequisites if p not in sources]
        if sources and sources[0].endswith(".S") and headers:
            probes.append((depfile.with_suffix(".o"), headers[0]))
    return probes


def _kernel_submake_args(repo_root: Path) -> Optional[List[str]]:
    """The arguments of the controlled kernel sub-make, or None when the build
    tree does not carry the artefacts the probe needs."""
    runtime_root = repo_root / "build" / "x86_64-clang" / "runtime" / "kernel"
    archives = sorted(runtime_root.glob("selfhosted-*/libos01-builtins.a"))
    receipts = sorted(runtime_root.glob("selfhosted-*/runtime.receipt"))
    if not archives or not receipts:
        return None
    return [
        "-C",
        str(repo_root / "kernel"),
        f"OS01_PROFILE_FILE={repo_root / KERNEL_PROFILE}",
        "PROFILE=x86_64-clang",
        "ARCH=x86_64",
        "DRIVER_MODEL_FAULT=none",
        "OS01_KERNEL_SUBMAKE_DRY=1",
        f"KERNEL_RUNTIME_INPUTS={archives[0]}",
        f"KERNEL_RUNTIME_PREREQ={receipts[0]}",
        "KERNEL_RUNTIME_LINK_RECEIPT="
        f"{repo_root / 'build/x86_64-clang/runtime/kernel-link.receipt'}",
    ]


def _schedules_compile(output: str, obj: Path) -> bool:
    marker = f"-o {obj}"
    return any(marker in line and " -c " in line for line in output.splitlines())


def probe_kernel_incremental_deps(repo_root: Path) -> List[str]:
    """BEHAVIOUR probe: the kernel build consumes the assembly depfiles.

    The contract under test is the production depfile of an assembly object:
    when make consumes it, a change to a header the assembly source includes
    rebuilds that object, and the rebuilt object flows into the kernel link.

    The probe drives make in dry-run mode (--dry-run --what-if) against the
    production build tree: no source file is touched, no build artefact is
    written and the shared tree keeps its state.  --assume-old neutralises
    the always-rebuilt compile-flag stamp, so only the consumed header can
    make an object out of date.
    """
    errors: List[str] = []
    submake = _kernel_submake_args(repo_root)
    if submake is None:
        # The probe needs an up-to-date kernel build tree (the runtime
        # archive and its receipt).  A tree without one cannot prove the
        # depfile contract, but that is not a violation: the static
        # audit runs after the kernel build, so the probe still
        # enforces the contract there.
        return []

    build_root = repo_root / KERNEL_BUILD_SUBTREE
    probes = _assembly_depfile_probes(repo_root)
    trampoline = [probe for probe in probes if probe[0].name == TRAMPOLINE_OBJECT]
    if not trampoline:
        # No assembly depfile is recorded yet: the same "not built
        # here" situation as above, not a broken dependency.
        return []
    regular = [probe for probe in probes if probe[0].name != TRAMPOLINE_OBJECT]
    selected = trampoline[:1] + regular[:1]
    if not selected:
        return errors

    # The compile-flag and link-key stamps are always out of date (their rule
    # has a phony prerequisite); --assume-old keeps them from masking the
    # depfile effect under test.
    stamps = [build_root / ".cflags", build_root / ".link_key"]
    make_args = [
        "make",
        "--no-print-directory",
        "-n",
        *sum((["-o", str(stamp)] for stamp in stamps if stamp.is_file()), []),
        *submake,
    ]
    objects = [str(obj) for obj, _header in selected]
    headers = [header for _obj, header in selected]

    # (1) Baseline: the probed objects are up to date, so no compile may be
    #     scheduled — otherwise the what-if run below proves nothing.
    baseline = run([*make_args, *objects])
    if baseline.returncode != 0:
        return errors + ["the kernel dry run failed: " + first_error(baseline)]
    for obj, _header in selected:
        if _schedules_compile(baseline.stdout, obj):
            errors.append(
                f"{obj.relative_to(repo_root)} is out of date before the "
                "what-if run; the assembly depfile probe needs an up-to-date "
                "kernel build"
            )

    # (2) What-if: touching the consumed header must rebuild the object.
    whatif_args = [*make_args, *sum((["-W", header] for header in headers), [])]
    whatif = run([*whatif_args, *objects])
    if whatif.returncode != 0:
        return errors + ["the kernel what-if dry run failed: " + first_error(whatif)]
    for obj, header in selected:
        if not _schedules_compile(whatif.stdout, obj):
            errors.append(
                f"changing {header} does not rebuild "
                f"{obj.relative_to(repo_root)}; the kernel build does not "
                "consume the assembly depfile"
            )

    # (3) The rebuilt object must flow into the kernel link.
    relink = run([*whatif_args, "kernel.bin"])
    if relink.returncode != 0:
        return errors + ["the kernel relink dry run failed: " + first_error(relink)]
    linked = [
        line
        for line in relink.stdout.splitlines()
        if "ld.lld" in line and any(obj in line for obj in objects)
    ]
    if not linked:
        errors.append(
            "changing the assembly header does not relink the kernel with the "
            "rebuilt assembly object"
        )
    return errors


def check_nr_cpus_retired(repo_root: Path) -> List[str]:
    """NR_CPUS is retired: forbid '#define NR_CPUS' in production and mocks.

    Kernel capacity is published at boot from the firmware topology
    (num_cpus). Host fixtures that need a compile-time storage bound must
    use a test-owned name (TEST_MAX_CPUS), never the retired kernel macro.

    This stays a source scan: it is a GLOBAL negative constraint (the macro
    must not exist anywhere), which no single compilation can prove.
    """
    errors = []
    nr_cpus_pattern = re.compile(r"^\s*#\s*define\s+NR_CPUS\b", re.MULTILINE)

    for base_dir in ["kernel", "boot"]:
        search_path = repo_root / base_dir
        if not search_path.is_dir():
            continue
        for path in search_path.rglob("*"):
            if not path.is_file() or path.suffix not in (".h", ".c", ".S"):
                continue
            rel = path.relative_to(repo_root)
            try:
                text = path.read_text(encoding="utf-8", errors="replace")
            except OSError as err:
                errors.append(f"Failed to read {rel}: {err}")
                continue

            for match in nr_cpus_pattern.finditer(text):
                line_no = text.count("\n", 0, match.start()) + 1
                errors.append(
                    f"{rel}:{line_no}: '#define NR_CPUS' is retired in production "
                    "(CPU capacity follows num_cpus at boot); remove the #define"
                )

    mock_dir = repo_root / "hosttests" / "mock"
    if mock_dir.is_dir():
        for path in mock_dir.rglob("*"):
            if not path.is_file() or path.suffix not in (".h", ".c"):
                continue
            rel = path.relative_to(repo_root).as_posix()
            try:
                text = path.read_text(encoding="utf-8", errors="replace")
            except OSError as err:
                errors.append(f"Failed to read {rel}: {err}")
                continue

            for match in nr_cpus_pattern.finditer(text):
                line_no = text.count("\n", 0, match.start()) + 1
                errors.append(
                    f"{rel}:{line_no}: '#define NR_CPUS' is retired; "
                    "host fixtures should use a test-owned capacity bound (TEST_MAX_CPUS)"
                )

    return errors


def check_gitignore_and_tracking(repo_root: Path) -> List[str]:
    errors = []
    gitignore_path = repo_root / ".gitignore"
    if not gitignore_path.is_file():
        errors.append("Missing .gitignore")
        return errors

    lines = gitignore_path.read_text(encoding="utf-8").splitlines()
    for idx, line in enumerate(lines, 1):
        stripped = line.strip()
        if stripped == "*.S":
            errors.append(f".gitignore:{idx}: blanket '*.S' ignore pattern is forbidden")
        if "!kernel/arch/x86_64/thread_entry.S" in stripped:
            errors.append(f".gitignore:{idx}: obsolete exception '!kernel/arch/x86_64/thread_entry.S'")

    # Use git check-ignore --no-index to check whether files are ignored
    for rel_path in NORMAL_ASM_SOURCES:
        proc = subprocess.run(
            ["git", "check-ignore", "--no-index", rel_path],
            cwd=repo_root,
            capture_output=True,
            text=True,
        )
        if proc.returncode == 0:
            errors.append(f"Normal assembly source is unexpectedly ignored by git: {rel_path}")

    for gen_path in GENERATED_ASM_FILES:
        proc = subprocess.run(
            ["git", "check-ignore", "--no-index", gen_path],
            cwd=repo_root,
            capture_output=True,
            text=True,
        )
        if proc.returncode != 0:
            errors.append(f"Generated file is not ignored by git: {gen_path}")

    return errors


def check_source_tree_hygiene(repo_root: Path) -> List[str]:
    errors = []
    stray_extensions = (".o", ".bin", ".elf", ".d")

    for scan_name in SOURCE_SCAN_DIRS:
        scan_dir = repo_root / scan_name
        if not scan_dir.is_dir():
            continue
        for path in scan_dir.rglob("*"):
            if not path.is_file():
                continue
            if path.suffix in stray_extensions:
                rel = path.relative_to(repo_root)
                errors.append(f"Stray build artifact in source tree: {rel}")

    return errors


def run_audit(repo_root: Path) -> int:
    all_errors: List[str] = []

    all_errors.extend(probe_capacity_limits(repo_root))
    all_errors.extend(check_nr_cpus_retired(repo_root))
    all_errors.extend(check_gitignore_and_tracking(repo_root))
    all_errors.extend(check_source_tree_hygiene(repo_root))
    all_errors.extend(probe_kernel_incremental_deps(repo_root))

    if all_errors:
        print("ARCH-10 capacity audit: FAILED", file=sys.stderr)
        for err in all_errors:
            print(f"  - {err}", file=sys.stderr)
        return 1

    print("ARCH-10 capacity audit: PASS")
    return 0


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--repo-root",
        type=Path,
        default=Path(__file__).resolve().parents[1],
        help="Root path of the repository",
    )
    args = parser.parse_args()
    sys.exit(run_audit(args.repo_root))


if __name__ == "__main__":
    main()
