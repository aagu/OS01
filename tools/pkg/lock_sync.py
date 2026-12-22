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

from tools.pkg.plan import _build_graph, _fingerprint_graph, validate_lock  # noqa: E402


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


def _sync_lock_v3(
    *,
    lock: dict[str, Any],
    lock_path: Path,
    policy_path: Path,
    profiles: list[str] | None,
    packages: list[str] | None,
    add_missing: bool,
    base_url: str | None,
    prefix: str,
    dry_run: bool,
) -> dict[str, Any]:
    targets = lock.get("targets") or {}
    selected_profiles = profiles if profiles else sorted(targets.keys())
    selected_pkgs = set(packages) if packages else None
    store_url = _resolve_store_url(policy_path, base_url)
    clean = prefix.strip("/")

    latest_by_profile: dict[str, dict[str, Any]] = {}
    for profile in selected_profiles:
        if profile not in targets:
            raise LockSyncError(f"profile {profile!r} not found in {lock_path}")
        latest = _fetch_json(f"{store_url}/{clean}/latest/{profile}.json")
        if latest.get("format") != 1 or latest.get("profile") != profile:
            raise LockSyncError(f"invalid pkg-cache latest pointer for {profile}")
        latest_by_profile[profile] = latest.get("packages") or {}

    pkg_map = lock.get("packages") or {}
    changes: list[str] = []

    def _resolved_version(pkg_name: str) -> tuple[str | None, dict[str, Any] | None]:
        versions: set[str] = set()
        sample: dict[str, Any] | None = None
        for prof, pdict in latest_by_profile.items():
            rec = pdict.get(pkg_name)
            if not isinstance(rec, dict) or not isinstance(rec.get("version"), str):
                return None, None
            versions.add(rec["version"])
            if sample is None:
                sample = rec
        if len(versions) != 1:
            raise LockSyncError(
                f"external package {pkg_name!r} has inconsistent versions across profiles: {sorted(versions)}"
            )
        return next(iter(versions)), sample

    for pkg_name, pkg_entry in sorted(pkg_map.items()):
        if selected_pkgs is not None and pkg_name not in selected_pkgs:
            continue
        ver, _ = _resolved_version(pkg_name)
        if ver is not None and pkg_entry.get("version") != ver:
            pkg_entry["version"] = ver
            changes.append(f"{pkg_name} -> {ver}")

    all_latest_names: set[str] = set()
    for pdict in latest_by_profile.values():
        all_latest_names.update(pdict.keys())
    new_candidates = (
        sorted(selected_pkgs - set(pkg_map.keys()))
        if selected_pkgs is not None
        else (sorted(all_latest_names - set(pkg_map.keys())) if add_missing else [])
    )
    for pkg_name in new_candidates:
        ver, sample = _resolved_version(pkg_name)
        if ver is None or sample is None:
            continue
        rec_outputs = sample.get("outputs") or {}
        outputs_spec: dict[str, Any] = {}
        for out_name, rec_out in sorted(rec_outputs.items()):
            if not isinstance(rec_out, dict):
                continue
            domain = rec_out.get("domain") or ("host" if out_name.endswith("-host") else "target")
            requires = [r for r in (rec_out.get("requires") or []) if isinstance(r, str)]
            outputs_spec[out_name] = {
                "build_edges": requires,
                "domain": domain,
                "runtime_edges": [],
            }
        pkg_map[pkg_name] = {
            "outputs": outputs_spec,
            "publish": False,
            "version": ver,
        }
        changes.append(f"+{pkg_name}@{ver}")

    validate_lock(lock)
    if changes and not dry_run:
        lock_path.write_text(json.dumps(lock, indent=2, sort_keys=True) + "\n", encoding="utf-8")

    return {"lock": str(lock_path), "dry_run": dry_run, "changes": changes}


def sync_lock(
    *,
    lock_path: Path,
    policy_path: Path,
    profiles: list[str] | None = None,
    packages: list[str] | None = None,
    sync_sdk: bool = False,
    add_missing: bool = False,
    base_url: str | None = None,
    prefix: str = "pkg-cache",
    dry_run: bool = False,
) -> dict[str, Any]:
    lock = json.loads(lock_path.read_text(encoding="utf-8"))
    if lock.get("format") == 3:
        return _sync_lock_v3(
            lock=lock,
            lock_path=lock_path,
            policy_path=policy_path,
            profiles=profiles,
            packages=packages,
            add_missing=add_missing,
            base_url=base_url,
            prefix=prefix,
            dry_run=dry_run,
        )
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

            if changed:
                target_changes.append(pkg_name)
                if isinstance(rec.get("recipe_commit"), str) and len(rec["recipe_commit"]) == 40:
                    target_entry["recipes_commit"] = rec["recipe_commit"]

        # Bootstrap newly added external packages from latest/<profile>.json when
        # explicitly requested via --packages or --add-missing.
        new_candidates = (
            sorted(selected_pkgs - set(pkg_map.keys()))
            if selected_pkgs is not None
            else (sorted(set(latest_pkgs.keys()) - set(pkg_map.keys())) if add_missing else [])
        )
        for pkg_name in new_candidates:
            rec = latest_pkgs.get(pkg_name)
            if not isinstance(rec, dict):
                continue
            rec_outputs = rec.get("outputs")
            if not isinstance(rec_outputs, dict) or not rec_outputs:
                continue
            outputs_map: dict[str, Any] = {}
            for out_name, rec_out in sorted(rec_outputs.items()):
                if not isinstance(rec_out, dict):
                    continue
                domain = rec_out.get("domain") or ("host" if out_name.endswith("-host") else "target")
                requires = [r for r in (rec_out.get("requires") or []) if isinstance(r, str)]
                outputs_map[out_name] = {
                    "build_edges": requires,
                    "build_inputs": [],
                    "digest": rec_out["digest"],
                    "domain": domain,
                    "fingerprint": "",
                    "runtime_edges": [],
                    "size": rec_out["size"],
                }
            if not outputs_map:
                continue
            pkg_map[pkg_name] = {
                "outputs": outputs_map,
                "publish": False,
                "recipe_digest": rec["recipe_digest"],
                "recipe_path": f"packages/{pkg_name}",
                "revision": rec["revision"],
                "source": "external",
                "source_digest": rec["source_digest"],
                "version": rec["version"],
            }
            target_changes.append(pkg_name)
            if isinstance(rec.get("recipe_commit"), str) and len(rec["recipe_commit"]) == 40:
                target_entry["recipes_commit"] = rec["recipe_commit"]

        # Recompute output fingerprints and build_inputs across the target graph
        # so native deps (e.g. libc-dev) and downstream external packages stay
        # consistent with plan.py after any sdk_sha256 or package update.
        graph = _build_graph(target_entry)
        effective_pkg = {
            name: (pkg["recipe_digest"], pkg["source_digest"])
            for name, pkg in pkg_map.items()
        }
        current_fp, _ = _fingerprint_graph(
            graph,
            effective_pkg,
            target_entry,
            target_entry["sdk_sha256"],
            target_entry.get("variant", "normal"),
            target_entry.get("mode", "release"),
        )
        for pkg_name, pkg_entry in sorted(pkg_map.items()):
            pkg_fp_changed = False
            for out_name, out_entry in (pkg_entry.get("outputs") or {}).items():
                new_fp = current_fp[out_name]
                if out_entry.get("fingerprint") != new_fp:
                    out_entry["fingerprint"] = new_fp
                    pkg_fp_changed = True
                new_inputs = [
                    {
                        "name": edge,
                        "digest": graph[edge]["digest"],
                        "fingerprint": current_fp[edge],
                    }
                    for edge in out_entry.get("build_edges") or []
                    if edge in graph
                ]
                if out_entry.get("build_inputs") != new_inputs:
                    out_entry["build_inputs"] = new_inputs
                    pkg_fp_changed = True
            if pkg_fp_changed and pkg_name not in target_changes:
                target_changes.append(pkg_name)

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
    parser.add_argument("--add-missing", action="store_true", help="Also add external packages present in latest pointer but missing from lock")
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
            add_missing=args.add_missing,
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
