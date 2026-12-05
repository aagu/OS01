#!/usr/bin/env python3
"""Static boundary audit: boot/ must never reference kernel/ headers or sources."""

import argparse
import pathlib
import sys


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repo-root", default=".")
    args = parser.parse_args()

    boot_dir = pathlib.Path(args.repo_root) / "boot"
    violations = []
    for path in sorted(boot_dir.rglob("*")):
        if not path.is_file():
            continue
        if path.suffix not in {".c", ".h", ".S", ".s"} and path.name != "Makefile":
            continue
        try:
            text = path.read_text(encoding="utf-8")
        except UnicodeDecodeError:
            continue
        for lineno, line in enumerate(text.splitlines(), 1):
            if "kernel/" in line:
                violations.append(f"{path.as_posix()}:{lineno}: {line.strip()}")

    if violations:
        print("FAIL: boot/ references kernel/:", file=sys.stderr)
        for v in violations:
            print(f"  {v}", file=sys.stderr)
        return 1

    print("PASS: boot/ has no kernel/ references")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
