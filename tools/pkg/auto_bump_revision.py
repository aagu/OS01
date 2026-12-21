#!/usr/bin/env python3
"""Auto-bump native package revisions when built .ospkg content conflicts with GCS.

Keeps OS01's immutable identity contract intact (`(name, version, revision, arch,
platform, abi)` always maps to one `.ospkg` digest) without requiring manual
revision edits on every code change.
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

from tools.pkg import plan, release, v2  # noqa: E402


class AutoBumpError(RuntimeError):
    pass


def _resolve_store_url(policy_path: Path, base_url: str | None) -> str:
    if base_url:
        return base_url.rstrip("/")
    policy = json.loads(policy_path.read_text(encoding="utf-8"))
    url = (policy.get("store") or {}).get("url")
    if not isinstance(url, str) or not url.strip():
        raise AutoBumpError(f"store.url missing in {policy_path}")
    return url.strip().rstrip("/")


def _fetch_identity(base_url: str, rec: dict[str, Any]) -> dict[str, Any] | None:
    rel = release.identity_record_path(Path("."), rec).as_posix()
    url = f"{base_url}/{rel}"
    req = urllib.request.Request(url, method="GET")
    try:
        with urllib.request.urlopen(req, timeout=30) as resp:
            return json.loads(resp.read().decode("utf-8"))
    except urllib.error.HTTPError as exc:
        if exc.code == 404:
            return None
        raise AutoBumpError(f"GET {url} failed (HTTP {exc.code})") from exc
    except (urllib.error.URLError, json.JSONDecodeError) as exc:
        raise AutoBumpError(f"GET {url} failed: {exc}") from exc


def _identity_matches(existing: dict[str, Any], rec: dict[str, Any]) -> bool:
    return (
        existing.get("sha256") == rec.get("sha256")
        and existing.get("manifest_sha256") == rec.get("manifest_sha256")
        and existing.get("size") == rec.get("size")
    )


def check_and_bump(
    *,
    repo_dir: Path,
    lock_path: Path,
    profile: str,
    policy_path: Path,
    recipes_dir: Path,
    out_path: Path | None = None,
    base_url: str | None = None,
    max_probe: int = 1000,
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
    store_url = _resolve_store_url(policy_path, base_url)

    bumped: dict[str, dict[str, Any]] = {}
    for rec in sorted(records, key=lambda r: r["name"]):
        name = rec["name"]
        existing = _fetch_identity(store_url, rec)
        if existing is None or _identity_matches(existing, rec):
            continue

        locked = lock_pkgs.get(name)
        if locked is not None and locked.get("source") != "native":
            raise AutoBumpError(
                f"external package {name} {rec['version']} rev {rec['revision']} "
                "conflicts with published GCS identity; bump revision in os01-packages"
            )

        recipe_path = recipes_dir / name / "recipe.json"
        if not recipe_path.is_file():
            raise AutoBumpError(
                f"native package {name} conflicts with GCS identity but {recipe_path} is missing"
            )

        cur_rev = int(rec["revision"])
        new_rev = cur_rev + 1
        found = False
        for _ in range(max_probe):
            probe = dict(rec, revision=new_rev)
            if _fetch_identity(store_url, probe) is None:
                found = True
                break
            new_rev += 1
        if not found:
            raise AutoBumpError(
                f"could not find unused revision for {name} {rec['version']} after {max_probe} probes"
            )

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
    parser = argparse.ArgumentParser(description="Auto-bump native package revisions on GCS identity conflict")
    sub = parser.add_subparsers(dest="cmd", required=True)

    p_chk = sub.add_parser("check-and-bump", help="Check INDEX.v2 against GCS identities and bump conflicting native recipes")
    p_chk.add_argument("--repo", required=True, type=Path)
    p_chk.add_argument("--lock", required=True, type=Path)
    p_chk.add_argument("--profile", required=True)
    p_chk.add_argument("--policy", default=ROOT / "config" / "ospkg" / "release-policy.json", type=Path)
    p_chk.add_argument("--recipes-dir", default=ROOT / "config" / "packages", type=Path)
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
