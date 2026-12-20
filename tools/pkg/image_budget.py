#!/usr/bin/env python3
"""Measure and check ospkg v2 image storage budgets (design §6/§8).

Metrics are measured from the built ext2 rootfs partition and the compose
metadata, never from the fixed-size disk.img container:

  used_blocks            ext2 superblock blocks_count - free_blocks_count
  used_bytes             used_blocks * block_size
  files                  regular file rows in rootfs.manifest
  inodes_used            ext2 superblock inodes_count - free_inodes_count
  max_txn_reserve_bytes  max over packages of (sum regular file sizes + 65536)
                         (matches ospkg preflight total_new_bytes + 65536)
"""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import sys
from typing import Any

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from qemutests.harness.disk_inspect import find_ext2_partition  # noqa: E402

# ospkg apply preflight requires total_new_bytes + 65536 bytes free.
PREFLIGHT_RESERVE_BYTES = 65536
METRICS = (
    "used_blocks",
    "used_bytes",
    "files",
    "inodes_used",
    "max_txn_reserve_bytes",
)
BUDGET_KEYS = {
    "used_blocks": "max_used_blocks",
    "used_bytes": "max_used_bytes",
    "files": "max_files",
    "inodes_used": "max_inodes_used",
    "max_txn_reserve_bytes": "max_txn_reserve_bytes",
}


class BudgetError(Exception):
    """Raised when a measurement input or budget check is invalid."""


def _manifest_counts(manifest: Path) -> dict[str, int]:
    counts = {"file": 0, "symlink": 0, "dir": 0}
    for line in manifest.read_text(encoding="utf-8").splitlines():
        if not line:
            continue
        kind = line.split("\t", 1)[0]
        if kind not in counts:
            raise BudgetError(f"{manifest}: unknown manifest row kind {kind!r}")
        counts[kind] += 1
    return counts


def _package_txn_sizes(meta_dir: Path) -> dict[str, int]:
    files_dir = meta_dir / "files"
    if not files_dir.is_dir():
        raise BudgetError(f"{meta_dir}: missing per-package files directory")
    totals: dict[str, int] = {}
    for path in sorted(files_dir.glob("*.list")):
        total = 0
        for line in path.read_text(encoding="utf-8").splitlines():
            if not line or line.startswith("#"):
                continue
            fields = line.split("\t")
            if fields[0] != "file":
                continue
            if len(fields) < 7:
                raise BudgetError(f"{path}: malformed file row {line!r}")
            try:
                total += int(fields[6])
            except ValueError as exc:
                raise BudgetError(f"{path}: invalid size in {line!r}") from exc
        totals[path.stem] = total
    if not totals:
        raise BudgetError(f"{meta_dir}: no per-package file lists found")
    return totals


def measure_image(
    *,
    profile: str,
    image_set: str,
    disk_img: Path,
    manifest: Path,
    meta_dir: Path,
) -> dict[str, Any]:
    found = find_ext2_partition(disk_img)
    if found is None:
        raise BudgetError(f"{disk_img}: no ext2 rootfs partition found")
    _part, info = found
    used_blocks = info.blocks_count - info.free_blocks_count
    used_bytes = used_blocks * info.block_size
    inodes_used = info.inodes_count - info.free_inodes_count
    counts = _manifest_counts(manifest)
    txn_sizes = _package_txn_sizes(meta_dir)
    largest_package, largest_bytes = max(
        txn_sizes.items(), key=lambda item: (item[1], item[0])
    )
    return {
        "format": 1,
        "profile": profile,
        "image_set": image_set,
        "block_size": info.block_size,
        "blocks_count": info.blocks_count,
        "free_blocks_count": info.free_blocks_count,
        "used_blocks": used_blocks,
        "used_bytes": used_bytes,
        "inodes_count": info.inodes_count,
        "free_inodes_count": info.free_inodes_count,
        "inodes_used": inodes_used,
        "files": counts["file"],
        "dirs": counts["dir"],
        "symlinks": counts["symlink"],
        "largest_package": largest_package,
        "largest_package_bytes": largest_bytes,
        "max_txn_reserve_bytes": largest_bytes + PREFLIGHT_RESERVE_BYTES,
        "free_bytes": info.free_blocks_count * info.block_size,
    }


def check_budget(measurement: dict[str, Any], config: dict[str, Any]) -> list[str]:
    errors: list[str] = []
    profile = measurement["profile"]
    image_set = measurement["image_set"]
    budgets = (config.get("budgets") or {}).get(profile)
    if not isinstance(budgets, dict):
        return [f"budget has no entry for profile {profile!r}"]
    expected_set = budgets.get("image_set")
    if expected_set != image_set:
        errors.append(
            f"{profile}: budget entry is for image_set {expected_set!r}, "
            f"got {image_set!r}"
        )
    for metric in METRICS:
        limit_key = BUDGET_KEYS[metric]
        limit = budgets.get(limit_key)
        if not isinstance(limit, int) or isinstance(limit, bool) or limit < 0:
            errors.append(f"{profile}: invalid budget {limit_key}={limit!r}")
            continue
        actual = measurement[metric]
        if actual > limit:
            errors.append(
                f"{profile}/{image_set}: {metric} {actual} exceeds budget {limit}"
            )
    baseline_name = budgets.get("require_reduction_vs")
    if baseline_name:
        baseline = (
            (config.get("measurements") or {})
            .get(profile, {})
            .get(baseline_name)
        )
        if not isinstance(baseline, dict):
            errors.append(
                f"{profile}: missing {baseline_name!r} baseline measurement"
            )
        else:
            for metric in METRICS:
                base_value = baseline.get(metric)
                if not isinstance(base_value, int):
                    errors.append(
                        f"{profile}: baseline {baseline_name} missing {metric}"
                    )
                    continue
                if measurement[metric] >= base_value:
                    errors.append(
                        f"{profile}/{image_set}: {metric} {measurement[metric]} "
                        f"is not below {baseline_name} baseline {base_value}"
                    )
    free_bytes = measurement["free_bytes"]
    reserve = measurement["max_txn_reserve_bytes"]
    min_free = budgets.get("min_free_bytes_for_txn", reserve)
    if free_bytes < reserve or free_bytes < int(min_free):
        errors.append(
            f"{profile}/{image_set}: free_bytes {free_bytes} cannot cover "
            f"max_txn_reserve_bytes {reserve} (min {min_free})"
        )
    return errors


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--profile", required=True)
    parser.add_argument("--image-set", required=True)
    parser.add_argument("--disk-img", required=True, type=Path)
    parser.add_argument("--manifest", required=True, type=Path)
    parser.add_argument("--meta-dir", required=True, type=Path)
    parser.add_argument("--budget", type=Path)
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--print-json", action="store_true")
    args = parser.parse_args(argv)

    try:
        measurement = measure_image(
            profile=args.profile,
            image_set=args.image_set,
            disk_img=args.disk_img,
            manifest=args.manifest,
            meta_dir=args.meta_dir,
        )
    except (BudgetError, OSError, ValueError) as exc:
        print(f"image_budget: ERROR: {exc}", file=sys.stderr)
        return 1

    if args.print_json:
        print(json.dumps(measurement, indent=2, sort_keys=True))
    if args.check:
        if args.budget is None:
            print("image_budget: --check requires --budget", file=sys.stderr)
            return 1
        try:
            config = json.loads(args.budget.read_text(encoding="utf-8"))
        except (OSError, ValueError) as exc:
            print(f"image_budget: cannot read budget {args.budget}: {exc}", file=sys.stderr)
            return 1
        errors = check_budget(measurement, config)
        if errors:
            for err in errors:
                print(f"image_budget: FAIL: {err}", file=sys.stderr)
            return 1
        print(
            f"image_budget: OK {args.profile} IMAGE_SET={args.image_set} "
            f"used_blocks={measurement['used_blocks']} "
            f"used_bytes={measurement['used_bytes']} "
            f"files={measurement['files']} "
            f"inodes_used={measurement['inodes_used']} "
            f"max_txn_reserve_bytes={measurement['max_txn_reserve_bytes']}"
        )
    elif not args.print_json:
        for key in (
            "used_blocks", "used_bytes", "files", "inodes_used",
            "max_txn_reserve_bytes", "free_bytes",
        ):
            print(f"{key}={measurement[key]}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
