#!/usr/bin/env python3
"""Query one field from config/packages.lock for Make rules."""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.pkg.plan import LockError, load_lock  # noqa: E402


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--lock", required=True, type=Path)
    parser.add_argument("--target", required=True)
    parser.add_argument("--package", required=True)
    parser.add_argument("--field", required=True, choices=("source", "recipe_digest", "source_digest", "version", "revision"))
    args = parser.parse_args(argv)
    try:
        lock = load_lock(args.lock)
        if args.target not in lock["targets"]:
            raise LockError(f"lock has no target {args.target!r}")
        packages = lock["targets"][args.target]["packages"]
        if args.package not in packages:
            raise LockError(f"lock target {args.target!r} has no package {args.package!r}")
        print(packages[args.package][args.field])
    except (LockError, OSError) as exc:
        print(f"lock-query: ERROR: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
