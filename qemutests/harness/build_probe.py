"""Helpers to read BUILD OUTPUT instead of build-script source text.

Every helper returns evaluated make values, "make -n" command lines or
artefact listings -- never the text of a Makefile or of a source file.
Asserting on a Makefile's literal spelling is a source-text pin
(docs/testing/testing-policy.md section 7).

The two entry points are:

  * make_var(repo_root, makefile, var, *extra) -- the EVALUATED value of a
    make variable.  The makefile is included by a throw-away probe
    makefile, so the value is the one the real build computes.
  * make_dry_run(repo_root, *targets, extra=None) -- the command lines
    "make -n" would run for the given targets.  Pass "-B" as the first
    target to make the answer independent of the build tree state.
"""
from __future__ import annotations

import re
import shlex
import subprocess
import tempfile
from pathlib import Path


def make_var(repo_root: Path, makefile: str, var: str, *extra: str) -> str:
    """Return the evaluated value of a make variable (empty string if unset).

    The makefile is included by a temporary probe makefile which defines a
    print-% target, so the returned string is the value the build itself
    computes -- not a spelling copied out of the makefile.
    """
    with tempfile.TemporaryDirectory(prefix="make-var-") as tmp:
        probe = Path(tmp) / "probe.mk"
        target = Path(makefile)
        if not target.is_absolute():
            target = repo_root / target
        probe.write_text(
            f"include {target}\n"
            "print-%: ; @echo $($*)\n",
        )
        proc = subprocess.run(
            ["make", "--no-print-directory", "-f", str(probe), f"print-{var}", *extra],
            cwd=repo_root, capture_output=True, text=True, check=False,
        )
        return proc.stdout.strip()


def make_dry_run(repo_root: Path, *targets: str, extra: list[str] | None = None) -> str:
    """Return the "make -n" output for the given targets."""
    proc = subprocess.run(
        ["make", "--no-print-directory", "-n", *targets, *(extra or [])],
        cwd=repo_root, capture_output=True, text=True, check=False,
    )
    return proc.stdout + proc.stderr


def make_database(repo_root: Path, *targets: str, extra: list[str] | None = None) -> str:
    """Return the make internal rule database ("make -p -n").

    The database spells out every target together with its prerequisites,
    so a dependency edge can be checked without reading any makefile.
    """
    proc = subprocess.run(
        ["make", "--no-print-directory", "-p", "-n", *targets, *(extra or [])],
        cwd=repo_root, capture_output=True, text=True, check=False,
    )
    return proc.stdout + proc.stderr


def compile_command(dry_run: str, source: str) -> str:
    """Return the "make -n" compile command line for one source file.

    The source may be spelled the way the makefile spells it (relative to
    the sub-make directory) or as the tail of the absolute path the
    command line uses.
    """
    for line in dry_run.splitlines():
        if not line.startswith("clang "):
            continue
        match = re.search(r" -c (\S+) ", line)
        if match is None:
            continue
        spelled = match.group(1)
        if spelled == source or spelled.endswith("/" + source):
            return line
    return ""


def compile_probe(command: str, source: str, out_dir: Path, cwd: Path) -> Path:
    """Re-run one real compile command with its output redirected.

    The command comes from "make -n", so the object is produced with the
    build own flags.  The resulting object is a build artefact: its symbol
    table may be inspected (llvm-nm) without ever reading the source text.
    """
    out_dir.mkdir(parents=True, exist_ok=True)
    out = out_dir / (source.replace("/", "_") + ".o")
    args = shlex.split(command)
    rewritten: list[str] = []
    index = 0
    while index < len(args):
        if args[index] == "-o":
            rewritten += ["-o", str(out)]
            index += 2
            continue
        rewritten.append(args[index])
        index += 1
    proc = subprocess.run(rewritten, cwd=cwd, capture_output=True, text=True,
                          check=False, timeout=300)
    if proc.returncode != 0:
        raise RuntimeError(
            f"the probe compile of {source} failed:\n{proc.stderr[-2000:]}"
        )
    return out


def object_symbols(obj: Path, *, defined_only: bool = False) -> set[str]:
    """Return the symbol names of a compiled object (llvm-nm)."""
    cmd = ["llvm-nm"]
    if defined_only:
        cmd.append("--defined-only")
    cmd.append(str(obj))
    proc = subprocess.run(cmd, capture_output=True, text=True, check=False,
                          timeout=120)
    names: set[str] = set()
    for line in proc.stdout.splitlines():
        parts = line.split()
        if parts:
            names.add(parts[-1])
    return names
