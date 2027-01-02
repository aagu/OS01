#!/usr/bin/env python3
"""Auto-bump native package revisions using O(1) channel INDEX.v2 reads.

Instead of issuing one HTTP request per package identity, reads the current
`testing` and `stable` channel pointers and their `INDEX.v2` files (at most
4 GET requests per target regardless of package count).  If a native package
shares `(name, version)` with a published record whose content changed, its
revision is bumped to `max(local_rev, remote_revs) + 1` in one shot.

`release.py publish` still enforces the full immutable `identities/` check as
the final backstop.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import sys
import urllib.error
import urllib.request
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.pkg import _common, native, plan, signing, v2  # noqa: E402
from tools.pkg._common import resolve_store_url as _common_resolve_store_url  # noqa: E402


class AutoBumpError(RuntimeError):
    pass


# A lock target keyed for a secondary platform shares the global identity
# namespace with its build_profile's default platform channel.  When the
# secondary channel does not exist yet, compare against the build_profile's
# default platform so immutable identity conflicts are caught on first publish.
PROFILE_DEFAULT_PLATFORMS = {
    "aarch64-clang": "qemu-virt",
    "x86_64-clang": "x86_64-uefi",
}


def _resolve_store_url(policy_path: Path, base_url: str | None) -> str:
    url = _common_resolve_store_url(policy_path, base_url, error_cls=AutoBumpError)
    assert url is not None
    return url


def _public_get_bytes(url: str) -> bytes | None:
    req = urllib.request.Request(url, method="GET")
    try:
        with urllib.request.urlopen(req, timeout=30) as resp:
            return resp.read()
    except urllib.error.HTTPError as exc:
        if exc.code == 404:
            return None
        raise AutoBumpError(f"GET {url} failed (HTTP {exc.code})") from exc
    except urllib.error.URLError as exc:
        raise AutoBumpError(f"GET {url} failed: {exc}") from exc


def _fetch_channel_records(
    base_url: str,
    channel: str,
    arch: str,
    platform: str,
    abi: str,
) -> dict[str, dict[str, Any]]:
    """Fetch one channel's INDEX.v2 in 2 GET requests (current + INDEX.v2)."""
    cur_url = f"{base_url}/channels/{channel}/{arch}/{platform}/{abi}/current"
    cur_bytes = _public_get_bytes(cur_url)
    if cur_bytes is None:
        return {}
    pointer = signing.parse_channel_current(cur_bytes)
    payload = pointer.get("payload") or {}
    snapshot = payload.get("snapshot") if isinstance(payload, dict) else None
    if not isinstance(snapshot, str) or not snapshot:
        raise AutoBumpError(f"channel pointer missing snapshot: {cur_url}")
    idx_url = f"{base_url}/snapshots/{snapshot}/{arch}/{platform}/{abi}/INDEX.v2"
    idx_bytes = _public_get_bytes(idx_url)
    if idx_bytes is None:
        raise AutoBumpError(f"INDEX.v2 missing for {channel} snapshot {snapshot}: {idx_url}")
    try:
        _, records = v2.parse_index_v2(idx_bytes)
    except v2.FormatError:
        # Transition guard: skip legacy published rows whose version string
        # predates strict MAJOR.MINOR.PATCH[-rcN] validation (e.g. 2026-12-03).
        filtered: list[bytes] = []
        skipped = 0
        for raw in idx_bytes.splitlines():
            if not raw or raw.startswith(b"#"):
                filtered.append(raw)
                continue
            cols = raw.decode("utf-8").split("\t")
            if len(cols) == len(v2.INDEX_COLUMNS):
                try:
                    v2.validate_version(cols[1])
                except v2.FormatError:
                    skipped += 1
                    continue
            filtered.append(raw)
        if skipped == 0:
            raise
        _, records = v2.parse_index_v2(b"\n".join(filtered) + b"\n")
    return {rec["name"]: rec for rec in records}


def _content_matches(remote: dict[str, Any], local: dict[str, Any]) -> bool:
    return (
        remote.get("sha256") == local.get("sha256")
        and remote.get("manifest_sha256") == local.get("manifest_sha256")
        and remote.get("size") == local.get("size")
    )


def _load_external_packages(external_config: Path | None) -> dict[str, dict[str, Any]]:
    if external_config is None or not external_config.is_file():
        return {}
    doc = json.loads(external_config.read_text(encoding="utf-8"))
    pkgs = doc.get("packages")
    return pkgs if isinstance(pkgs, dict) else {}


def _resolve_external_revisions(
    name: str,
    ext_entry: dict[str, Any] | None,
    locked: dict[str, Any] | None,
    build_dir: Path | None,
) -> tuple[int | None, int]:
    """Return (upstream_rev, packaging_revision) for an external package."""
    pkg_rev = 0
    pkg_name = name
    if isinstance(ext_entry, dict):
        try:
            pkg_rev = _common.validate_packaging_revision(ext_entry, name, forbid_revision=False)
        except ValueError:
            pkg_rev = 0
        if isinstance(ext_entry.get("package"), str) and ext_entry["package"]:
            pkg_name = ext_entry["package"]

    upstream_rev: int | None = None
    if build_dir is not None:
        mat_path = build_dir / "pkg" / "packages" / pkg_name / "materialize.json"
        if mat_path.is_file():
            try:
                mat_doc = json.loads(mat_path.read_text(encoding="utf-8"))
            except (OSError, ValueError):
                mat_doc = {}
            mat_rev = mat_doc.get("revision")
            if isinstance(mat_rev, int) and not isinstance(mat_rev, bool) and mat_rev > 0:
                upstream_rev = mat_rev
    if upstream_rev is None and isinstance(locked, dict):
        locked_rev = locked.get("revision")
        if isinstance(locked_rev, int) and not isinstance(locked_rev, bool) and locked_rev > 0:
            upstream_rev = locked_rev
    return upstream_rev, pkg_rev


def check_and_bump(
    *,
    repo_dir: Path,
    lock_path: Path,
    profile: str,
    policy_path: Path,
    recipes_dir: Path,
    external_config: Path = ROOT / "config" / "packages" / "external.json",
    build_dir: Path | None = None,
    out_path: Path | None = None,
    base_url: str | None = None,
    channels: tuple[str, ...] = ("testing", "stable"),
) -> dict[str, Any]:
    index_path = repo_dir / "INDEX.v2"
    if not index_path.is_file():
        raise AutoBumpError(f"INDEX.v2 not found: {index_path}")
    _, records = v2.parse_index_v2(index_path.read_bytes())
    lock = json.loads(lock_path.read_text(encoding="utf-8"))
    target = (lock.get("targets") or {}).get(profile)
    if not isinstance(target, dict):
        raise AutoBumpError(f"profile {profile!r} not found in {lock_path}")
    lock_pkgs = target.get("packages") or {}
    ext_pkgs = _load_external_packages(external_config)
    store_url = _resolve_store_url(policy_path, base_url)

    # O(1) network calls: at most 2 GETs per channel/platform regardless of
    # package count.  Targets with a build_profile fall back to that profile's
    # default platform channel so a brand-new platform channel still sees
    # published identities.
    platforms = [target["platform"]]
    build_profile = target.get("build_profile")
    if isinstance(build_profile, str):
        fallback_platform = PROFILE_DEFAULT_PLATFORMS.get(build_profile)
        if fallback_platform and fallback_platform not in platforms:
            platforms.append(fallback_platform)
    remote_by_pkg: dict[str, list[dict[str, Any]]] = {}
    for ch in channels:
        for platform in platforms:
            ch_recs = _fetch_channel_records(
                store_url, ch, target["arch"], platform, target["abi"]
            )
            for name, rec in ch_recs.items():
                remote_by_pkg.setdefault(name, []).append(rec)

    bumped: dict[str, dict[str, Any]] = {}
    for rec in sorted(records, key=lambda r: r["name"]):
        name = rec["name"]
        version = rec["version"]
        cur_rev = int(rec["revision"])
        same_ver = [r for r in remote_by_pkg.get(name, []) if r["version"] == version]
        if not same_ver:
            continue

        max_remote_rev = max(int(r["revision"]) for r in same_ver)
        exact_rev = [r for r in same_ver if int(r["revision"]) == cur_rev]
        if cur_rev < max_remote_rev:
            # Local recipes reset to their committed revision while published
            # channels advance via auto-bump.  A stale local revision would
            # resurrect an older immutable identity binding, so bump past the
            # highest published revision even when that exact rev is retired.
            conflict = True
        else:
            # Same or newer revision: only conflict when a published record at
            # the exact revision has different content.
            conflict = bool(exact_rev) and not all(_content_matches(r, rec) for r in exact_rev)
        if not conflict:
            continue

        ext_entry = ext_pkgs.get(name) if isinstance(ext_pkgs.get(name), dict) else None
        lock_key = ext_entry.get("package", name) if ext_entry else name
        locked = lock_pkgs.get(lock_key)
        if locked is not None and locked.get("source") != "native":
            upstream_rev, pkg_rev = _resolve_external_revisions(
                name, ext_entry, locked, build_dir
            )
            rev_detail = (
                f"upstream_rev={upstream_rev}, packaging_revision={pkg_rev}"
                if upstream_rev is not None
                else f"packaging_revision={pkg_rev}"
            )
            if cur_rev < max_remote_rev:
                raise AutoBumpError(
                    f"external package {name} {version} rev {cur_rev} ({rev_detail}) "
                    f"is behind published channel revision {max_remote_rev}; "
                    f"need effective revision >= {max_remote_rev + 1} "
                    "(bump upstream revision in os01-packages or "
                    "packaging_revision in config/packages/external.json)"
                )
            manifest_same = bool(exact_rev) and all(
                r.get("manifest_sha256") == rec.get("manifest_sha256")
                for r in exact_rev
            )
            if manifest_same:
                raise AutoBumpError(
                    f"external package {name} {version} rev {cur_rev} ({rev_detail}) "
                    "conflicts with published channel INDEX.v2: "
                    "packaging metadata changed in OS01 (manifest_sha256 unchanged); "
                    "bump packaging_revision in config/packages/external.json"
                )
            raise AutoBumpError(
                f"external package {name} {version} rev {cur_rev} ({rev_detail}) "
                "conflicts with published channel INDEX.v2: "
                "external payload changed (manifest_sha256 differs); "
                "bump revision in os01-packages "
                "(or bump packaging_revision in config/packages/external.json "
                "if repackaging intentionally)"
            )

        recipe_path = recipes_dir / name / "recipe.json"
        if not recipe_path.is_file():
            raise AutoBumpError(
                f"native package {name} conflicts with published channel INDEX.v2 "
                f"but {recipe_path} is missing"
            )

        max_rev = max(cur_rev, max_remote_rev)
        new_rev = max_rev + 1
        recipe = json.loads(recipe_path.read_text(encoding="utf-8"))
        recipe["revision"] = new_rev
        recipe_path.write_text(json.dumps(recipe, indent=2, sort_keys=True) + "\n", encoding="utf-8")
        bumped[name] = {"old_revision": cur_rev, "new_revision": new_rev}

    result = {"profile": profile, "bumped": bumped}
    if out_path is not None:
        out_path.parent.mkdir(parents=True, exist_ok=True)
        out_path.write_text(json.dumps(result, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    return result


def apply_bumps_to_lock(
    *,
    lock_path: Path,
    bump_files: list[Path],
    recipes_dir: Path,
    out_path: Path,
    external_config: Path = ROOT / "config" / "packages" / "external.json",
) -> dict[str, Any]:
    lock = json.loads(lock_path.read_text(encoding="utf-8"))
    ext_pkgs = _load_external_packages(external_config)
    applied: dict[str, dict[str, int]] = {}
    bumps_by_profile: dict[str, dict[str, Any]] = {}
    for bf in bump_files:
        doc = json.loads(bf.read_text(encoding="utf-8"))
        bumps_by_profile[doc["profile"]] = doc.get("bumped") or {}

    for profile, target in lock.get("targets", {}).items():
        bumped = bumps_by_profile.get(profile) or {}
        pkg_map = target["packages"]
        changed = False
        for name, info in sorted(bumped.items()):
            new_rev = int(info["new_revision"])
            pkg = pkg_map[name]
            pkg["revision"] = new_rev
            recipe_path = recipes_dir / name / "recipe.json"
            if recipe_path.is_file():
                recipe = json.loads(recipe_path.read_text(encoding="utf-8"))
                recipe["revision"] = new_rev
                pkg["recipe_digest"] = hashlib.sha256(
                    (json.dumps(recipe, indent=2, sort_keys=True) + "\n").encode("utf-8")
                ).hexdigest()
            applied.setdefault(profile, {})[name] = new_rev
            changed = True

        # Fold OS01-side packaging_revision offsets into the effective lock so
        # release.py validates the exact effective revisions built into INDEX.v2.
        ext_adjusted: set[str] = set()
        for out_name, entry in sorted(ext_pkgs.items()):
            if not isinstance(entry, dict):
                continue
            try:
                pkg_rev = _common.validate_packaging_revision(entry, out_name, forbid_revision=False)
            except ValueError:
                continue
            if pkg_rev <= 0:
                continue
            pkg_name = entry.get("package", out_name)
            if pkg_name in ext_adjusted or pkg_name not in pkg_map:
                continue
            pkg = pkg_map[pkg_name]
            if pkg.get("source") == "native":
                continue
            upstream_rev = pkg.get("revision")
            if not isinstance(upstream_rev, int) or isinstance(upstream_rev, bool) or upstream_rev <= 0:
                continue
            new_rev = upstream_rev + pkg_rev
            pkg["revision"] = new_rev
            applied.setdefault(profile, {})[pkg_name] = new_rev
            ext_adjusted.add(pkg_name)
            changed = True

        if not changed:
            continue

        graph = plan._build_graph(target)
        eff = {n: (p["recipe_digest"], p["source_digest"]) for n, p in pkg_map.items()}
        fps, _ = plan._fingerprint_graph(
            graph,
            eff,
            target,
            target["sdk_sha256"],
            target.get("variant", "normal"),
            target.get("mode", "release"),
        )
        for pkg_entry in pkg_map.values():
            for out_name, out_entry in (pkg_entry.get("outputs") or {}).items():
                out_entry["fingerprint"] = fps[out_name]
                out_entry["build_inputs"] = [
                    {
                        "name": edge,
                        "digest": graph[edge]["digest"],
                        "fingerprint": fps[edge],
                    }
                    for edge in out_entry.get("build_edges") or []
                    if edge in graph
                ]

    plan.validate_lock(lock)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(lock, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    return {"out": str(out_path), "applied": applied}



def _extract_startup_id(entry: Any) -> str | None:
    if isinstance(entry, str):
        parts = entry.split(":", 2)
        if parts and parts[0].strip():
            return parts[0].strip()
        return None
    if isinstance(entry, dict):
        raw_id = entry.get("id")
        if isinstance(raw_id, str) and raw_id.strip():
            return raw_id.strip()
    return None


def preflight(
    *,
    lock_path: Path = ROOT / "config" / "packages.lock",
    external_config: Path = ROOT / "config" / "packages" / "external.json",
    recipes_dir: Path = ROOT / "config" / "packages",
    set_dir: Path = ROOT / "config" / "image-sets",
    inittab_paths: tuple[Path, ...] = (ROOT / "config" / "inittab",),
    inittab_d_dir: Path | None = None,
    profiles: tuple[str, ...] = ("x86_64-clang", "aarch64-clang"),
    policy_path: Path = ROOT / "config" / "ospkg" / "release-policy.json",
    resolved_lock_path: Path | None = None,
    offline: bool = False,
    base_url: str | None = None,
    channels: tuple[str, ...] = ("testing", "stable"),
    strict_ci: bool = False,
    sdk_json_path: Path | None = None,
    out_path: Path | None = None,
) -> dict[str, Any]:
    """Read-only fast preflight validation for OSPKG metadata, closure, inittab SSOT, and remote revisions."""
    errors: list[str] = []
    warnings: list[str] = []
    skipped_checks: list[str] = []
    effective_strict_ci = bool(strict_ci or os.environ.get("OSPKG_STRICT_CI") == "1")

    packages_dir_env = os.environ.get("PACKAGES_DIR", "").strip()
    if packages_dir_env:
        msg = (
            f"PACKAGES_DIR={packages_dir_env!r} is set in environment "
            "(local source override bypasses GCS pkg-cache and is forbidden in CI releases)"
        )
        if effective_strict_ci:
            errors.append(msg)
        else:
            warnings.append(msg)

    if not lock_path.is_file():
        raise AutoBumpError(f"lock file not found: {lock_path}")
    if not external_config.is_file():
        raise AutoBumpError(f"external config not found: {external_config}")

    lock = json.loads(lock_path.read_text(encoding="utf-8"))
    ext_doc = json.loads(external_config.read_text(encoding="utf-8"))
    ext_pkgs = ext_doc.get("packages")
    if not isinstance(ext_pkgs, dict):
        raise AutoBumpError(f"{external_config}: missing 'packages' object")

    lock_fmt = lock.get("format")
    lock_targets = lock.get("targets") or {}
    for prof in profiles:
        if prof not in lock_targets:
            errors.append(f"profile {prof!r} missing from {lock_path}")

    # 1. Schema & SSOT checks on external.json against packages.lock
    for out_name, entry in sorted(ext_pkgs.items()):
        if not isinstance(entry, dict):
            errors.append(f"external.json: package {out_name!r} must be an object")
            continue
        if "revision" in entry:
            errors.append(
                f"external.json: package {out_name!r} must not declare 'revision' "
                "(use 'packaging_revision' for OS01-side packaging bumps)"
            )
        pkg_rev = entry.get("packaging_revision", 0)
        if not isinstance(pkg_rev, int) or isinstance(pkg_rev, bool) or pkg_rev < 0:
            errors.append(
                f"external.json: package {out_name!r} has invalid packaging_revision {pkg_rev!r} "
                "(must be a non-negative integer)"
            )
        pkg_name = entry.get("package", out_name)
        stage_name = str(entry.get("stage", entry.get("output", out_name)))

        if lock_fmt == 3:
            pkg_spec = (lock.get("packages") or {}).get(pkg_name)
            specs_to_check = [("lock", pkg_spec)]
        else:
            specs_to_check = [
                (prof, ((lock_targets.get(prof) or {}).get("packages") or {}).get(pkg_name))
                for prof in profiles
                if prof in lock_targets
            ]

        for scope, pkg_spec in specs_to_check:
            if not isinstance(pkg_spec, dict):
                errors.append(
                    f"external.json: package {out_name!r} (lock key {pkg_name!r}) missing in {scope}"
                )
                continue
            if pkg_spec.get("publish", True) is False:
                errors.append(
                    f"external.json: package {out_name!r} (lock key {pkg_name!r}) has publish=false in {scope}"
                )
            outputs = pkg_spec.get("outputs") or {}
            out_spec = outputs.get(stage_name)
            if not isinstance(out_spec, dict):
                errors.append(
                    f"external.json: package {out_name!r} stage {stage_name!r} missing in {scope} outputs"
                )
            else:
                domain = out_spec.get("domain")
                if domain not in ("target", "noarch"):
                    errors.append(
                        f"external.json: package {out_name!r} stage {stage_name!r} has non-publishable "
                        f"domain {domain!r} (expected 'target' or 'noarch')"
                    )
            if "version" in entry and entry["version"] != pkg_spec.get("version"):
                errors.append(
                    f"external.json: package {out_name!r} version {entry['version']!r} "
                    f"does not match {scope} version {pkg_spec.get('version')!r}"
                )

    # Load native recipes and validate dual-arch image-set closures
    recipes: dict[str, dict[str, Any]] = {}
    checked_sets: list[str] = []
    try:
        recipes = native.load_native_recipes(recipes_dir)
        ext_loaded = native.load_external_config(external_config)
        set_files = sorted(set_dir.glob("*.json")) if set_dir.is_dir() else []
        checked_sets = [sf.stem for sf in set_files]
        for arch in ("x86_64", "aarch64"):
            avail = native.available_packages(recipes, ext_loaded, arch)
            for sf in set_files:
                roots = native.load_set_roots(sf.stem, set_dir)
                native.select_closure(roots, avail)
    except (native.NativeError, v2.FormatError, OSError) as exc:
        errors.append(f"closure/recipe validation failed: {exc}")

    # 2. /etc/inittab.d drop-in SSOT & legacy startup guard
    pkg_startup_ids: set[str] = set()
    for recipe in recipes.values():
        for arch in ("x86_64", "aarch64"):
            try:
                lines = native._recipe_string_entries(recipe, "startup", arch)
            except native.NativeError:
                lines = []
            for line in lines:
                errors.append(
                    f"recipe {recipe.get('name', '?')}: legacy 'startup' entry {line!r} is retired; "
                    "ship a drop-in file under /etc/inittab.d/ instead"
                )
                sid = _extract_startup_id(line)
                if sid:
                    pkg_startup_ids.add(sid)
    for ext_name, entry in ext_pkgs.items():
        if not isinstance(entry, dict):
            continue
        for item in entry.get("startup") or []:
            errors.append(
                f"external.json: package {ext_name!r} legacy 'startup' entry {item!r} is retired; "
                "ship a drop-in file under /etc/inittab.d/ instead"
            )
            sid = _extract_startup_id(item)
            if sid:
                pkg_startup_ids.add(sid)

    dropin_dir = inittab_d_dir if inittab_d_dir is not None else (ROOT / "config" / "inittab.d")
    dropin_seen: dict[str, str] = {}
    if dropin_dir.is_dir():
        for df in sorted(p for p in dropin_dir.iterdir() if p.is_file() and not p.name.startswith(".")):
            for lineno, raw in enumerate(df.read_text(encoding="utf-8").splitlines(), 1):
                stripped = raw.strip()
                if not stripped or stripped.startswith("#"):
                    continue
                sid = _extract_startup_id(stripped)
                if sid:
                    if sid != "tty1" and sid in dropin_seen:
                        errors.append(
                            f"{df}:{lineno}: duplicate startup id {sid!r} (already in {dropin_seen[sid]})"
                        )
                    dropin_seen[sid] = str(df)
                    pkg_startup_ids.add(sid)

    checked_inittabs: list[str] = []
    for inittab_path in inittab_paths:
        if not inittab_path.is_file():
            continue
        checked_inittabs.append(str(inittab_path))
        for lineno, raw in enumerate(inittab_path.read_text(encoding="utf-8").splitlines(), 1):
            stripped = raw.strip()
            if not stripped or stripped.startswith("#"):
                continue
            sid = _extract_startup_id(stripped)
            if sid and sid != "tty1" and sid in pkg_startup_ids:
                errors.append(
                    f"{inittab_path}:{lineno}: duplicate startup id {sid!r} is already managed by /etc/inittab.d"
                )

    # 2b. Optional SDK manifest target/ABI parity check
    if sdk_json_path is not None:
        if not sdk_json_path.is_file():
            errors.append(f"sdk.json not found: {sdk_json_path}")
        else:
            try:
                sdk_doc = json.loads(sdk_json_path.read_text(encoding="utf-8"))
            except (OSError, ValueError) as exc:
                errors.append(f"cannot read sdk.json {sdk_json_path}: {exc}")
            else:
                sdk_prof = sdk_doc.get("profile")
                sdk_target = sdk_doc.get("target")
                sdk_abi = sdk_doc.get("abi")
                if not isinstance(sdk_prof, str) or sdk_prof not in lock_targets:
                    errors.append(
                        f"sdk.json {sdk_json_path}: profile {sdk_prof!r} not found in {lock_path}"
                    )
                else:
                    lt = lock_targets[sdk_prof]
                    exp_target = lt.get("target")
                    exp_abi = lt.get("abi")
                    if exp_target and sdk_target != exp_target:
                        errors.append(
                            f"sdk.json {sdk_json_path}: target {sdk_target!r} != lock target {exp_target!r} for {sdk_prof}"
                        )
                    if exp_abi and sdk_abi != exp_abi:
                        errors.append(
                            f"sdk.json {sdk_json_path}: abi {sdk_abi!r} != lock abi {exp_abi!r} for {sdk_prof}"
                        )

    # 3. Online remote revision pre-check (when not offline and revisions are available)
    remote_checks: dict[str, int] = {}
    if offline:
        skipped_checks.append("remote_revision_monotonicity")
    else:
        eff_lock_path = resolved_lock_path if resolved_lock_path is not None else lock_path
        if resolved_lock_path is not None and not resolved_lock_path.is_file():
            errors.append(f"resolved lock file not found: {resolved_lock_path}")
        else:
            eff_lock = json.loads(eff_lock_path.read_text(encoding="utf-8"))
            eff_targets = eff_lock.get("targets") or {}
            store_url: str | None = None
            for prof in profiles:
                target = eff_targets.get(prof)
                if not isinstance(target, dict):
                    if resolved_lock_path is not None:
                        errors.append(f"profile {prof!r} missing from {eff_lock_path}")
                    continue
                target_pkgs = target.get("packages") or {}
                has_revs = any(
                    isinstance((target_pkgs.get(entry.get("package", out_name)) or {}).get("revision"), int)
                    for out_name, entry in ext_pkgs.items()
                    if isinstance(entry, dict)
                )
                if not has_revs:
                    remote_checks[prof] = 0
                    continue
                if store_url is None:
                    store_url = _resolve_store_url(policy_path, base_url)
                platforms = [target["platform"]]
                build_profile = target.get("build_profile")
                if isinstance(build_profile, str):
                    fallback_platform = PROFILE_DEFAULT_PLATFORMS.get(build_profile)
                    if fallback_platform and fallback_platform not in platforms:
                        platforms.append(fallback_platform)
                remote_by_pkg: dict[str, list[dict[str, Any]]] = {}
                for ch in channels:
                    for platform in platforms:
                        ch_recs = _fetch_channel_records(
                            store_url, ch, target["arch"], platform, target["abi"]
                        )
                        for name, rec in ch_recs.items():
                            remote_by_pkg.setdefault(name, []).append(rec)

                checked_count = 0
                for out_name, entry in sorted(ext_pkgs.items()):
                    if not isinstance(entry, dict):
                        continue
                    only_arch = entry.get("only_arch") or []
                    if only_arch and target["arch"] not in only_arch:
                        continue
                    pkg_name = entry.get("package", out_name)
                    locked = target_pkgs.get(pkg_name)
                    if not isinstance(locked, dict):
                        continue
                    upstream_rev = locked.get("revision")
                    if not isinstance(upstream_rev, int) or isinstance(upstream_rev, bool) or upstream_rev <= 0:
                        continue
                    try:
                        pkg_rev = _common.validate_packaging_revision(entry, out_name, forbid_revision=False)
                        effective_rev = _common.effective_revision(upstream_rev, pkg_rev)
                    except ValueError:
                        continue
                    version = entry.get("version") or locked.get("version")
                    checked_count += 1
                    same_ver = [r for r in remote_by_pkg.get(out_name, []) if r["version"] == version]
                    if not same_ver:
                        continue
                    max_remote_rev = max(int(r["revision"]) for r in same_ver)
                    if effective_rev < max_remote_rev:
                        errors.append(
                            f"{prof}: external package {out_name} {version} effective_rev={effective_rev} "
                            f"(upstream_rev={upstream_rev} + packaging_revision={pkg_rev}) "
                            f"< published revision {max_remote_rev}; "
                            "bump revision in os01-packages or packaging_revision in config/packages/external.json"
                        )
                remote_checks[prof] = checked_count

    if errors:
        raise AutoBumpError(
            f"preflight failed with {len(errors)} error(s):\n"
            + "\n".join(f"  - {e}" for e in errors)
        )

    result = {
        "status": "ok",
        "offline": offline,
        "strict_ci": effective_strict_ci,
        "profiles": list(profiles),
        "checked_external_packages": len(ext_pkgs),
        "checked_native_recipes": len(recipes),
        "checked_image_sets": checked_sets,
        "checked_inittab_files": checked_inittabs,
        "remote_checks": remote_checks,
        "warnings": warnings,
        "skipped_checks": skipped_checks,
    }
    if out_path is not None:
        out_path.parent.mkdir(parents=True, exist_ok=True)
        out_path.write_text(json.dumps(result, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    return result

def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Auto-bump native package revisions using channel INDEX.v2")
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_chk = sub.add_parser("check-and-bump", help="Compare INDEX.v2 against channel pointers and bump conflicting native recipes")
    p_chk.add_argument("--repo", required=True, type=Path)
    p_chk.add_argument("--lock", required=True, type=Path)
    p_chk.add_argument("--profile", required=True)
    p_chk.add_argument("--policy", default=ROOT / "config" / "ospkg" / "release-policy.json", type=Path)
    p_chk.add_argument("--recipes-dir", default=ROOT / "config" / "packages", type=Path)
    p_chk.add_argument("--external-config", default=ROOT / "config" / "packages" / "external.json", type=Path)
    p_chk.add_argument("--build-dir", default=None, type=Path)
    p_chk.add_argument("--out", default=None, type=Path)
    p_chk.add_argument("--base-url", default=None)

    p_app = sub.add_parser("apply-lock", help="Apply bumped-revisions JSON files into an effective lock file")
    p_app.add_argument("--lock", required=True, type=Path)
    p_app.add_argument("--bumps", action="append", required=True, type=Path)
    p_app.add_argument("--recipes-dir", default=ROOT / "config" / "packages", type=Path)
    p_app.add_argument("--external-config", default=ROOT / "config" / "packages" / "external.json", type=Path)
    p_app.add_argument("--out", required=True, type=Path)

    p_pre = sub.add_parser("preflight", help="Run fast read-only metadata, closure, inittab SSOT, and remote revision preflight")
    p_pre.add_argument("--lock", default=ROOT / "config" / "packages.lock", type=Path)
    p_pre.add_argument("--external-config", default=ROOT / "config" / "packages" / "external.json", type=Path)
    p_pre.add_argument("--recipes-dir", default=ROOT / "config" / "packages", type=Path)
    p_pre.add_argument("--set-dir", default=ROOT / "config" / "image-sets", type=Path)
    p_pre.add_argument("--profiles", default="x86_64-clang,aarch64-clang")
    p_pre.add_argument("--policy", default=ROOT / "config" / "ospkg" / "release-policy.json", type=Path)
    p_pre.add_argument("--resolved-lock", default=None, type=Path)
    p_pre.add_argument("--offline", action="store_true")
    p_pre.add_argument("--strict-ci", action="store_true", help="Treat CI-only violations (e.g. PACKAGES_DIR) as fatal errors")
    p_pre.add_argument("--sdk-json", default=None, type=Path, help="Optional sdk.json to verify target/ABI parity against lock")
    p_pre.add_argument("--base-url", default=None)
    p_pre.add_argument("--out", default=None, type=Path)

    args = parser.parse_args(argv)
    try:
        if args.cmd == "check-and-bump":
            res = check_and_bump(
                repo_dir=args.repo,
                lock_path=args.lock,
                profile=args.profile,
                policy_path=args.policy,
                recipes_dir=args.recipes_dir,
                external_config=args.external_config,
                build_dir=args.build_dir,
                out_path=args.out,
                base_url=args.base_url,
            )
            print(json.dumps(res, indent=2, sort_keys=True))
            return 0
        if args.cmd == "apply-lock":
            res = apply_bumps_to_lock(
                lock_path=args.lock,
                bump_files=args.bumps,
                recipes_dir=args.recipes_dir,
                external_config=args.external_config,
                out_path=args.out,
            )
            print(json.dumps(res, indent=2, sort_keys=True))
            return 0
        if args.cmd == "preflight":
            prof_list = tuple(x.strip() for x in args.profiles.split(",") if x.strip())
            res = preflight(
                lock_path=args.lock,
                external_config=args.external_config,
                recipes_dir=args.recipes_dir,
                set_dir=args.set_dir,
                profiles=prof_list,
                policy_path=args.policy,
                resolved_lock_path=args.resolved_lock,
                offline=args.offline,
                base_url=args.base_url,
                strict_ci=args.strict_ci,
                sdk_json_path=args.sdk_json,
                out_path=args.out,
            )
            print(json.dumps(res, indent=2, sort_keys=True))
            return 0
    except AutoBumpError as exc:
        print(f"auto_bump_revision: error: {exc}", file=sys.stderr)
        return 1
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
