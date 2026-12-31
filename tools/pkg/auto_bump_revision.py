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
import sys
import urllib.error
import urllib.request
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.pkg import plan, signing, v2  # noqa: E402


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
    if base_url:
        return base_url.rstrip("/")
    policy = json.loads(policy_path.read_text(encoding="utf-8"))
    url = (policy.get("store") or {}).get("url")
    if not isinstance(url, str) or not url.strip():
        raise AutoBumpError(f"store.url missing in {policy_path}")
    return url.strip().rstrip("/")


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
        raw_pkg_rev = ext_entry.get("packaging_revision", 0)
        if isinstance(raw_pkg_rev, int) and not isinstance(raw_pkg_rev, bool) and raw_pkg_rev >= 0:
            pkg_rev = raw_pkg_rev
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
) -> dict[str, Any]:
    lock = json.loads(lock_path.read_text(encoding="utf-8"))
    applied: dict[str, dict[str, int]] = {}

    for bf in bump_files:
        doc = json.loads(bf.read_text(encoding="utf-8"))
        profile = doc["profile"]
        bumped = doc.get("bumped") or {}
        if not bumped:
            continue
        target = lock["targets"][profile]
        pkg_map = target["packages"]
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
    p_app.add_argument("--out", required=True, type=Path)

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
