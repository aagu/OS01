#!/usr/bin/env python3
"""Audit static archive (.a) members against their authoritative .objlist.stamp files.

Ensures:
1. Every archive and its corresponding objlist stamp exist.
2. Every member in the archive is a .o object file (rejecting accidentally
   archived .stamp / .key files).
3. The multiset (collections.Counter) of actual archive member basenames
   equals the multiset of expected object basenames listed in the stamp.
   Multiset comparison preserves intentional duplicate basenames across
   subdirectories (e.g. libc.a has stdlib/exit.o + unistd/exit.o and
   time/time.o + unistd/time.o) while catching any stale, extra, or
   missing members.
"""

from __future__ import annotations

import argparse
from collections import Counter
import os
from pathlib import Path
import subprocess
import sys


def _parse_check_spec(raw: str) -> tuple[Path, Path]:
    if ":" not in raw:
        raise argparse.ArgumentTypeError(
            f"--check expects <archive>:<stamp>, got {raw!r}"
        )
    archive_str, stamp_str = raw.rsplit(":", 1)
    if not archive_str or not stamp_str:
        raise argparse.ArgumentTypeError(
            f"--check expects non-empty <archive>:<stamp>, got {raw!r}"
        )
    return Path(archive_str), Path(stamp_str)


def audit_one(ar_tool: str, archive: Path, stamp: Path) -> list[str]:
    errors: list[str] = []
    if not archive.is_file():
        return [f"{archive}: archive file not found"]
    if not stamp.is_file():
        return [f"{stamp}: objlist stamp file not found (for {archive})"]

    raw_expected = [
        line.strip()
        for line in stamp.read_text(encoding="utf-8").splitlines()
        if line.strip()
    ]
    if not raw_expected:
        return [f"{stamp}: objlist stamp is empty (for {archive})"]

    expected_names: list[str] = []
    for entry in raw_expected:
        name = os.path.basename(entry)
        if not name.endswith(".o"):
            errors.append(
                f"{stamp}: unexpected non-.o entry {entry!r} in objlist stamp"
            )
        expected_names.append(name)

    proc = subprocess.run(
        [ar_tool, "t", str(archive)],
        capture_output=True,
        text=True,
        check=False,
    )
    if proc.returncode != 0:
        detail = (proc.stderr or proc.stdout).strip()
        return [
            f"{archive}: `{ar_tool} t` failed (rc={proc.returncode}): {detail}"
        ]

    actual_names = [
        line.strip() for line in proc.stdout.splitlines() if line.strip()
    ]
    if not actual_names:
        return [f"{archive}: archive contains no members"]

    non_obj = [m for m in actual_names if not m.endswith(".o")]
    if non_obj:
        errors.append(
            f"{archive}: non-.o member(s) archived: {', '.join(non_obj)}"
        )

    expected_counts = Counter(expected_names)
    actual_counts = Counter(actual_names)

    if actual_counts != expected_counts:
        stale = actual_counts - expected_counts
        missing = expected_counts - actual_counts
        if stale:
            items = ", ".join(
                f"{k} (x{v})" if v > 1 else k for k, v in sorted(stale.items())
            )
            errors.append(f"{archive}: stale/unexpected member(s): {items}")
        if missing:
            items = ", ".join(
                f"{k} (x{v})" if v > 1 else k
                for k, v in sorted(missing.items())
            )
            errors.append(f"{archive}: missing expected member(s): {items}")

    return errors


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Audit static archives against .objlist.stamp files."
    )
    parser.add_argument(
        "--ar",
        default="llvm-ar",
        help="Archive inspection tool (default: llvm-ar)",
    )
    parser.add_argument(
        "--check",
        dest="checks",
        action="append",
        required=True,
        type=_parse_check_spec,
        metavar="ARCHIVE:STAMP",
        help="Archive and objlist stamp pair to verify (repeatable)",
    )
    args = parser.parse_args(argv)

    all_errors: list[str] = []
    for archive, stamp in args.checks:
        errs = audit_one(args.ar, archive, stamp)
        if errs:
            all_errors.extend(errs)
        else:
            count = len(
                [
                    l
                    for l in stamp.read_text(encoding="utf-8").splitlines()
                    if l.strip()
                ]
            )
            print(f"PASS: {archive} ({count} members)")

    if all_errors:
        for err in all_errors:
            print(f"FAIL: {err}", file=sys.stderr)
        return 1

    print(f"[archive-audit] PASS ({len(args.checks)} archive(s) verified)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
