#!/usr/bin/env python3
"""Sync external package entries in config/packages.lock from GCS pkg-cache/latest/.

Updates ONLY the selected external packages whose digests changed, leaving all
unchanged external packages and all native package entries untouched so lock
diffs stay minimal and drift-free.
"""

from __future__ import annotations

import argparse
import json
import sys
import urllib.error
import urllib.request
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.pkg.plan import compute_output_fingerprint, validate_lock  # noqa: E402


class LockSyncError(RuntimeError):
    pass


def _resolve_store_url(policy_path: Path, base_url: str | None) -> str:
    if base_url:
        return base_url.rstrip("/")
    policy = json.loads(policy_path.read_text(encoding="utf-8"))
    url = (policy.get("store") or {}).get("url")
    if not isinstance(url, str) or not url.strip():
        raise LockSyncError(f"store.url missing in {policy_path}")
    return url.strip().rstrip("/")


def _fetch_json(url: str) -> dict[str, Any]:
    req = urllib.request.Request(url, method="GET")
    try:
        with urllib.request.urlopen(req, timeout=60) as resp:
            return json.loads(resp.read().decode("utf-8"))
    except (urllib.error.HTTPError, urllib.error.URLError, json.JSONDecodeError) as exc:
        raise LockSyncError(f"failed to fetch {url}: {exc}") from exc


def sync_lock(
    *,
    lock_path: Path,
    policy_path: Path,
    profiles: list[str] | None = None,
    packages: list[str] | None = None,
    sync_sdk: bool = False,
    base_url: str | None = None,
    prefix: str = "pkg-cache",
    dry_run: bool = False,
) -> dict[str, Any]:
    lock = json.loads(lock_path.read_text(encoding="utf-8"))
    targets = lock.get("targets") or {}
    selected_profiles = profiles if profiles else sorted(targets.keys())
    selected_pkgs = set(packages) if packages else None
    store_url = _resolve_store_url(policy_path, base_url)
    clean = prefix.strip("/")

    changes: dict[str, list[str]] = {}
    for profile in selected_profiles:
        if profile not in targets:
            raise LockSyncError(f"profile {profile!r} not found in {lock_path}")
        target_entry = targets[profile]
        latest = _fetch_json(f"{store_url}/{clean}/latest/{profile}.json")
        if latest.get("format") != 1 or latest.get("profile") != profile:
            raise LockSyncError(f"invalid pkg-cache latest pointer for {profile}")

        latest_pkgs = latest.get("packages") or {}
        target_changes: list[str] = []

        if sync_sdk and latest.get("sdk_sha256") and latest["sdk_sha256"] != target_entry["sdk_sha256"]:
            target_entry["sdk_sha256"] = latest["sdk_sha256"]
            target_changes.append(f"sdk_sha256 -> {latest['sdk_sha256'][:12]}")

        pkg_map = target_entry.get("packages") or {}
        for pkg_name, pkg_entry in sorted(pkg_map.items()):
            if pkg_entry.get("source") != "external":
                continue
            if selected_pkgs is not None and pkg_name not in selected_pkgs:
                continue
            rec = latest_pkgs.get(pkg_name)
            if not isinstance(rec, dict):
                continue

            changed = False
            for fld in ("version", "revision", "recipe_digest", "source_digest"):
                if rec.get(fld) is not None and pkg_entry.get(fld) != rec.get(fld):
                    pkg_entry[fld] = rec[fld]
                    changed = True

            rec_outputs = rec.get("outputs") or {}
            for out_name, out_entry in (pkg_entry.get("outputs") or {}).items():
                rec_out = rec_outputs.get(out_name)
                if not isinstance(rec_out, dict):
                    continue
                if out_entry.get("digest") != rec_out.get("digest") or out_entry.get("size") != rec_out.get("size"):
                    out_entry["digest"] = rec_out["digest"]
                    out_entry["size"] = rec_out["size"]
                    changed = True
                # Recompute fingerprint to stay consistent with tools/pkg/plan.py
                node = {
                    "package": pkg_name,
                    "name": out_name,
                    "version": pkg_entry["version"],
                    "revision": pkg_entry["revision"],
                    "source": "external",
                    "recipe_digest": pkg_entry["recipe_digest"],
                    "source_digest": pkg_entry["source_digest"],
                    "sdk_sha256": target_entry["sdk_sha256"],
                    "target": target_entry["target"],
                    "abi": target_entry["abi"],
                    "platform": target_entry["platform"],
                    "variant": target_entry.get("variant", "normal"),
                    "mode": target_entry.get("mode", "release"),
                }
                new_fp = compute_output_fingerprint(node, out_entry.get("build_inputs") or [])
                if out_entry.get("fingerprint") != new_fp:
                    out_entry["fingerprint"] = new_fp
                    changed = True

            if changed:
                target_changes.append(pkg_name)
                if isinstance(rec.get("recipe_commit"), str) and len(rec["recipe_commit"]) == 40:
                    target_entry["recipes_commit"] = rec["recipe_commit"]

        if target_changes:
            changes[profile] = target_changes

    validate_lock(lock)
    if changes and not dry_run:
        lock_path.write_text(json.dumps(lock, indent=2, sort_keys=True) + "\n", encoding="utf-8")

    return {"lock": str(lock_path), "dry_run": dry_run, "changes": changes}


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Sync external packages in config/packages.lock from GCS pkg-cache")
    parser.add_argument("--lock", default=ROOT / "config" / "packages.lock", type=Path)
    parser.add_argument("--policy", default=ROOT / "config" / "ospkg" / "release-policy.json", type=Path)
    parser.add_argument("--profile", action="append", default=None, help="Limit sync to profile(s)")
    parser.add_argument("--packages", default="", help="Comma or space separated external packages to sync")
    parser.add_argument("--sync-sdk", action="store_true", help="Also sync target sdk_sha256 from latest pointer")
    parser.add_argument("--base-url", default=None, help="Override GCS store URL (for testing)")
    parser.add_argument("--dry-run", action="store_true")
    args = parser.parse_args(argv)

    pkgs = [p for p in args.packages.replace(",", " ").split() if p] if args.packages else None
    try:
        res = sync_lock(
            lock_path=args.lock,
            policy_path=args.policy,
            profiles=args.profile,
            packages=pkgs,
            sync_sdk=args.sync_sdk,
            base_url=args.base_url,
            dry_run=args.dry_run,
        )
        print(json.dumps(res, indent=2, sort_keys=True))
        return 0
    except LockSyncError as exc:
        print(f"lock_sync: error: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
