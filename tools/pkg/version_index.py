#!/usr/bin/env python3
"""Version-indexed GCS lookup and format-3 lock expansion for OS01 external packages.

Resolves version-pinned entries in ``config/packages.lock`` (format 3) against
``<store_url>/<prefix>/by-version/<profile>/<package>/<version>.json`` using
HTTP ``ETag`` / ``If-None-Match`` conditional requests with an offline-safe
local pointer cache under ``<cache_root>/by-version/``.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import sys
import tempfile
import urllib.error
import urllib.request
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.pkg.cache import Cache  # noqa: E402


class VersionIndexError(RuntimeError):
    pass


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _is_hex_digest(value: Any, length: int = 64) -> bool:
    if not isinstance(value, str) or len(value) != length:
        return False
    try:
        int(value, 16)
    except ValueError:
        return False
    return value == value.lower()


def _atomic_write(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp = tempfile.mkstemp(prefix=f".{path.name}.", dir=path.parent)
    try:
        with os.fdopen(fd, "wb") as fh:
            fh.write(data)
        os.replace(tmp, path)
    finally:
        if os.path.exists(tmp):
            os.unlink(tmp)


def validate_version_record(
    record: Any,
    *,
    profile: str,
    package: str,
    version: str,
    target_entry: dict[str, Any] | None = None,
) -> dict[str, Any]:
    if not isinstance(record, dict):
        raise VersionIndexError(f"by-version record for {profile}/{package}@{version} must be a JSON object")
    if record.get("format") != 1:
        raise VersionIndexError(
            f"unsupported by-version record format {record.get('format')!r} for {profile}/{package}@{version}"
        )
    if record.get("profile") != profile:
        raise VersionIndexError(
            f"by-version profile mismatch for {package}@{version}: expected {profile!r}, got {record.get('profile')!r}"
        )
    if record.get("package") != package:
        raise VersionIndexError(
            f"by-version package mismatch: expected {package!r}, got {record.get('package')!r}"
        )
    if record.get("version") != version:
        raise VersionIndexError(
            f"by-version version mismatch for {profile}/{package}: expected {version!r}, got {record.get('version')!r}"
        )
    if target_entry is not None:
        for fld in ("target", "abi"):
            if record.get(fld) != target_entry.get(fld):
                raise VersionIndexError(
                    f"by-version {fld} mismatch for {profile}/{package}@{version}: "
                    f"lock {target_entry.get(fld)!r} != remote {record.get(fld)!r}"
                )
    outputs = record.get("outputs")
    if not isinstance(outputs, dict) or not outputs:
        raise VersionIndexError(f"by-version record for {profile}/{package}@{version} has no outputs")
    for out_name, meta in outputs.items():
        if not isinstance(meta, dict):
            raise VersionIndexError(f"by-version output {out_name!r} for {package}@{version} must be an object")
        if not _is_hex_digest(meta.get("digest"), 64):
            raise VersionIndexError(f"by-version output {out_name!r} for {package}@{version} has invalid digest")
        size = meta.get("size")
        if not isinstance(size, int) or isinstance(size, bool) or size < 0:
            raise VersionIndexError(f"by-version output {out_name!r} for {package}@{version} has invalid size")
    return record


def resolve_version_record(
    *,
    store_url: str | None,
    profile: str,
    package: str,
    version: str,
    cache_root: Path,
    target_entry: dict[str, Any] | None = None,
    offline: bool = False,
    prefix: str = "pkg-cache",
) -> tuple[dict[str, Any], str]:
    """Return ``(record, pointer_origin)`` for ``(profile, package, version)``.

    ``pointer_origin`` is one of ``"offline-cache"``, ``"etag-cache"``, or ``"remote-index"``.
    """
    cache_file = cache_root / "by-version" / profile / package / f"{version}.json"
    etag_file = cache_root / "by-version" / profile / package / f"{version}.etag"

    cached_doc: dict[str, Any] | None = None
    if cache_file.is_file():
        try:
            cached_doc = json.loads(cache_file.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError):
            cached_doc = None

    if offline:
        if cached_doc is None:
            raise VersionIndexError(
                f"offline mode: cached by-version pointer missing for {profile}/{package}@{version} ({cache_file})"
            )
        return (
            validate_version_record(
                cached_doc, profile=profile, package=package, version=version, target_entry=target_entry
            ),
            "offline-cache",
        )

    if not store_url:
        if cached_doc is not None:
            return (
                validate_version_record(
                    cached_doc, profile=profile, package=package, version=version, target_entry=target_entry
                ),
                "offline-cache",
            )
        raise VersionIndexError(
            f"no remote pkg-cache store configured to resolve {profile}/{package}@{version}"
        )

    clean = prefix.strip("/")
    url = f"{store_url.rstrip('/')}/{clean}/by-version/{profile}/{package}/{version}.json"
    headers: dict[str, str] = {}
    cached_etag = ""
    if cached_doc is not None and etag_file.is_file():
        try:
            cached_etag = etag_file.read_text(encoding="utf-8").strip()
        except OSError:
            cached_etag = ""
    if cached_etag:
        headers["If-None-Match"] = cached_etag

    req = urllib.request.Request(url, headers=headers, method="GET")
    try:
        with urllib.request.urlopen(req, timeout=60) as resp:
            raw = resp.read()
            new_etag = (resp.headers.get("ETag") or "").strip()
    except urllib.error.HTTPError as exc:
        if exc.code == 304 and cached_doc is not None:
            return (
                validate_version_record(
                    cached_doc, profile=profile, package=package, version=version, target_entry=target_entry
                ),
                "etag-cache",
            )
        raise VersionIndexError(
            f"remote by-version index missing or unreadable ({url}, HTTP {exc.code}); "
            f"ensure os01-packages has published {package}@{version} for {profile}"
        ) from exc
    except urllib.error.URLError as exc:
        raise VersionIndexError(f"failed to fetch by-version index {url}: {exc}") from exc

    try:
        doc = json.loads(raw.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise VersionIndexError(f"invalid JSON in {url}: {exc}") from exc

    validated = validate_version_record(
        doc, profile=profile, package=package, version=version, target_entry=target_entry
    )
    _atomic_write(cache_file, (json.dumps(validated, indent=2, sort_keys=True) + "\n").encode("utf-8"))
    if new_etag:
        _atomic_write(etag_file, (new_etag + "\n").encode("utf-8"))
    elif etag_file.is_file():
        etag_file.unlink(missing_ok=True)
    return validated, "remote-index"


def _load_native_packages_v2(
    *,
    recipes_dir: Path,
    profile: str,
) -> dict[str, Any]:
    """Build synthetic v2 lock package entries for native recipes under config/packages."""
    packages: dict[str, Any] = {}
    zero_digest = "0" * 64
    # Virtual SDK build-edge provider referenced by external packages' build_edges.
    packages["libc-dev"] = {
        "outputs": {
            "libc-dev": {
                "build_edges": [],
                "build_inputs": [],
                "digest": zero_digest,
                "domain": "target",
                "fingerprint": zero_digest,
                "runtime_edges": [],
                "size": 0,
            }
        },
        "publish": False,
        "recipe_digest": _sha256_bytes(f"native:libc-dev:{profile}".encode("utf-8")),
        "recipe_path": "libc",
        "revision": 1,
        "source": "native",
        "source_digest": zero_digest,
        "version": "0.1.0",
    }

    if recipes_dir.is_dir():
        for recipe_path in sorted(recipes_dir.glob("*/recipe.json")):
            try:
                raw = recipe_path.read_bytes()
                doc = json.loads(raw.decode("utf-8"))
            except (OSError, UnicodeDecodeError, json.JSONDecodeError):
                continue
            if not isinstance(doc, dict) or doc.get("test_only"):
                continue
            name = doc.get("name")
            if not isinstance(name, str) or not name:
                continue
            deps = [d for d in (doc.get("depends") or []) if isinstance(d, str) and d]
            recipe_digest = _sha256_bytes(raw)
            packages[name] = {
                "outputs": {
                    name: {
                        "build_edges": list(deps),
                        "build_inputs": [],
                        "digest": zero_digest,
                        "domain": "target",
                        "fingerprint": zero_digest,
                        "runtime_edges": list(deps),
                        "size": 0,
                    }
                },
                "publish": True,
                "recipe_digest": recipe_digest,
                "recipe_path": f"config/packages/{name}",
                "revision": int(doc.get("revision", 1)),
                "source": "native",
                "source_digest": recipe_digest,
                "version": str(doc.get("version", "0.1.0")),
            }
    return packages


def expand_v3_lock_offline(
    lock_v3: dict[str, Any],
    *,
    recipes_dir: Path = ROOT / "config" / "packages",
) -> dict[str, Any]:
    """Expand a format-3 version lock into a format-2 graph offline (for plan.py --explain)."""
    from tools.pkg import plan as plan_mod

    zero_digest = "0" * 64
    zero_commit = "0" * 40
    targets_v2: dict[str, Any] = {}
    ext_pkgs = lock_v3.get("packages") or {}

    for profile, target_entry in sorted((lock_v3.get("targets") or {}).items()):
        pkg_map = _load_native_packages_v2(recipes_dir=recipes_dir, profile=profile)
        for pkg_name, spec in sorted(ext_pkgs.items()):
            ver = spec["version"]
            outs_spec = spec.get("outputs") or {pkg_name: {"domain": "target", "build_edges": [], "runtime_edges": []}}
            outputs_v2: dict[str, Any] = {}
            for out_name, out_spec in sorted(outs_spec.items()):
                outputs_v2[out_name] = {
                    "build_edges": list(out_spec.get("build_edges") or []),
                    "build_inputs": [],
                    "digest": zero_digest,
                    "domain": out_spec.get("domain", "target"),
                    "fingerprint": zero_digest,
                    "runtime_edges": list(out_spec.get("runtime_edges") or []),
                    "size": 0,
                }
            ver_hash = _sha256_bytes(f"external:{pkg_name}@{ver}".encode("utf-8"))
            pkg_map[pkg_name] = {
                "outputs": outputs_v2,
                "publish": bool(spec.get("publish", True)),
                "recipe_digest": ver_hash,
                "recipe_path": spec.get("recipe_path", f"packages/{pkg_name}"),
                "revision": 1,
                "source": "external",
                "source_digest": ver_hash,
                "version": ver,
            }

        t2: dict[str, Any] = {
            "abi": target_entry["abi"],
            "arch": target_entry["arch"],
            "channel": target_entry.get("channel", "local"),
            "mode": target_entry.get("mode", "release"),
            "packages": pkg_map,
            "platform": target_entry["platform"],
            "recipes_commit": zero_commit,
            "sdk_sha256": zero_digest,
            "target": target_entry["target"],
            "variant": target_entry.get("variant", "normal"),
        }
        t2["snapshot"] = target_entry.get("snapshot") or "local-version-lock"

        graph = plan_mod._build_graph(t2)
        eff = {n: (p["recipe_digest"], p["source_digest"]) for n, p in pkg_map.items()}
        fps, _ = plan_mod._fingerprint_graph(
            graph, eff, t2, t2["sdk_sha256"], t2["variant"], t2["mode"]
        )
        for pkg_entry in pkg_map.values():
            for out_name, out_entry in pkg_entry["outputs"].items():
                out_entry["fingerprint"] = fps[out_name]
                out_entry["build_inputs"] = [
                    {"name": e, "digest": graph[e]["digest"], "fingerprint": fps[e]}
                    for e in out_entry["build_edges"]
                    if e in graph
                ]
        targets_v2[profile] = t2

    return {"format": 2, "targets": targets_v2}


def resolve_v3_lock_to_v2(
    lock_v3: dict[str, Any],
    *,
    store_url: str,
    cache_root: Path,
    profiles: list[str] | None = None,
    sdk_sha256_by_profile: dict[str, str] | None = None,
    recipes_dir: Path = ROOT / "config" / "packages",
    offline: bool = False,
    prefix: str = "pkg-cache",
) -> tuple[dict[str, Any], dict[str, dict[str, Any]]]:
    """Resolve a format-3 version lock against GCS ``by-version/`` into a full format-2 lock.

    Returns ``(lock_v2, candidate_manifests_by_profile)``.
    """
    from tools.pkg import plan as plan_mod

    targets_v3 = lock_v3.get("targets") or {}
    selected = profiles if profiles else sorted(targets_v3.keys())
    ext_pkgs = lock_v3.get("packages") or {}

    targets_v2: dict[str, Any] = {}
    manifests: dict[str, dict[str, Any]] = {}

    for profile in selected:
        if profile not in targets_v3:
            raise VersionIndexError(f"profile {profile!r} not found in lock")
        target_entry = targets_v3[profile]
        build_profile = target_entry.get("build_profile", profile)
        pkg_map = _load_native_packages_v2(recipes_dir=recipes_dir, profile=build_profile)
        manifest_pkgs: dict[str, Any] = {}
        resolved_sdk_sha: str | None = (sdk_sha256_by_profile or {}).get(build_profile)
        resolved_recipes_commit: str | None = None

        for pkg_name, spec in sorted(ext_pkgs.items()):
            version = spec["version"]
            rec, _ = resolve_version_record(
                store_url=store_url,
                profile=build_profile,
                package=pkg_name,
                version=version,
                cache_root=cache_root,
                target_entry=target_entry,
                offline=offline,
                prefix=prefix,
            )
            if resolved_sdk_sha is None and _is_hex_digest(rec.get("sdk_sha256"), 64):
                resolved_sdk_sha = rec["sdk_sha256"]
            if resolved_recipes_commit is None and _is_hex_digest(rec.get("recipe_commit"), 40):
                resolved_recipes_commit = rec["recipe_commit"]

            rec_outputs = rec["outputs"]
            declared_outs = spec.get("outputs") or {}
            outputs_v2: dict[str, Any] = {}
            out_names = sorted(declared_outs.keys()) if declared_outs else sorted(rec_outputs.keys())
            for out_name in out_names:
                if out_name not in rec_outputs:
                    raise VersionIndexError(
                        f"by-version record for {profile}/{pkg_name}@{version} missing declared output {out_name!r}"
                    )
                rec_out = rec_outputs[out_name]
                decl_out = declared_outs.get(out_name) or {}
                domain = decl_out.get("domain") or rec_out.get("domain", "target")
                build_edges = list(decl_out.get("build_edges") if "build_edges" in decl_out else (rec_out.get("requires") or []))
                runtime_edges = list(decl_out.get("runtime_edges") or [])
                outputs_v2[out_name] = {
                    "build_edges": build_edges,
                    "build_inputs": [],
                    "digest": rec_out["digest"],
                    "domain": domain,
                    "fingerprint": "0" * 64,
                    "runtime_edges": runtime_edges,
                    "size": int(rec_out["size"]),
                }

            pkg_map[pkg_name] = {
                "outputs": outputs_v2,
                "publish": bool(spec.get("publish", True)),
                "recipe_digest": rec["recipe_digest"],
                "recipe_path": spec.get("recipe_path", f"packages/{pkg_name}"),
                "revision": int(rec["revision"]),
                "source": "external",
                "source_digest": rec["source_digest"],
                "version": rec["version"],
            }
            manifest_pkgs[pkg_name] = {
                "name": pkg_name,
                "version": rec["version"],
                "revision": int(rec["revision"]),
                "recipe_digest": rec["recipe_digest"],
                "source_digest": rec["source_digest"],
                "license": rec.get("license", "UNKNOWN"),
            }

        if not _is_hex_digest(resolved_sdk_sha, 64):
            raise VersionIndexError(f"could not determine sdk_sha256 for {profile}")
        if not _is_hex_digest(resolved_recipes_commit, 40):
            resolved_recipes_commit = "0" * 40

        t2: dict[str, Any] = {
            "abi": target_entry["abi"],
            "arch": target_entry["arch"],
            "channel": target_entry.get("channel", "local"),
            "mode": target_entry.get("mode", "release"),
            "packages": pkg_map,
            "platform": target_entry["platform"],
            "recipes_commit": resolved_recipes_commit,
            "sdk_sha256": resolved_sdk_sha,
            "target": target_entry["target"],
            "variant": target_entry.get("variant", "normal"),
        }
        t2["snapshot"] = target_entry.get("snapshot") or "local-version-lock"
        if "build_profile" in target_entry:
            t2["build_profile"] = build_profile

        graph = plan_mod._build_graph(t2)
        eff = {n: (p["recipe_digest"], p["source_digest"]) for n, p in pkg_map.items()}
        fps, _ = plan_mod._fingerprint_graph(
            graph, eff, t2, t2["sdk_sha256"], t2["variant"], t2["mode"]
        )
        for pkg_entry in pkg_map.values():
            for out_name, out_entry in pkg_entry["outputs"].items():
                out_entry["fingerprint"] = fps[out_name]
                out_entry["build_inputs"] = [
                    {"name": e, "digest": graph[e]["digest"], "fingerprint": fps[e]}
                    for e in out_entry["build_edges"]
                    if e in graph
                ]
        targets_v2[profile] = t2
        manifests[profile] = {
            "format": 1,
            "profile": profile,
            "target": target_entry["target"],
            "arch": target_entry["arch"],
            "platform": target_entry["platform"],
            "abi": target_entry["abi"],
            "sdk_sha256": resolved_sdk_sha,
            "recipes_commit": resolved_recipes_commit,
            "packages": manifest_pkgs,
        }

    lock_v2 = {"format": 2, "targets": targets_v2}
    plan_mod.validate_lock(lock_v2)
    return lock_v2, manifests


def _resolve_store_url(policy_path: Path, base_url: str | None) -> str:
    if base_url:
        return base_url.rstrip("/")
    policy = json.loads(policy_path.read_text(encoding="utf-8"))
    url = (policy.get("store") or {}).get("url")
    if not isinstance(url, str) or not url.strip():
        raise VersionIndexError(f"store.url missing in {policy_path}")
    return url.strip().rstrip("/")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Resolve format-3 version-pinned packages.lock via GCS by-version/")
    sub = parser.add_subparsers(dest="cmd", required=True)

    res = sub.add_parser("resolve-release", help="Resolve version-pinned lock into effective format-2 lock and candidate manifest")
    res.add_argument("--lock", default=ROOT / "config" / "packages.lock", type=Path)
    res.add_argument("--policy", default=ROOT / "config" / "ospkg" / "release-policy.json", type=Path)
    res.add_argument("--profile", action="append", default=None)
    res.add_argument("--sdk-json", type=Path, default=None, help="Optional sdk.json to supply sdk_sha256 for single profile")
    res.add_argument("--out-lock", type=Path, default=None)
    res.add_argument("--out-manifest", type=Path, default=None, help="Output candidate-manifest.json (single profile)")
    res.add_argument("--cache", type=Path, default=None)
    res.add_argument("--base-url", default=None)
    res.add_argument("--offline", action="store_true")

    args = parser.parse_args(argv)
    try:
        lock = json.loads(args.lock.read_text(encoding="utf-8"))
        if lock.get("format") != 3:
            raise VersionIndexError(f"expected format 3 lock, got {lock.get('format')!r}")
        store_url = _resolve_store_url(args.policy, args.base_url)
        cache = Cache(args.cache) if args.cache else Cache()
        sdk_map: dict[str, str] = {}
        if args.sdk_json:
            sdk = json.loads(args.sdk_json.read_text(encoding="utf-8"))
            if isinstance(sdk.get("profile"), str) and isinstance(sdk.get("archive_sha256"), str):
                sdk_map[sdk["profile"]] = sdk["archive_sha256"]
        lock_v2, manifests = resolve_v3_lock_to_v2(
            lock,
            store_url=store_url,
            cache_root=cache.root,
            profiles=args.profile,
            sdk_sha256_by_profile=sdk_map or None,
            offline=args.offline,
        )
        if args.out_lock:
            args.out_lock.parent.mkdir(parents=True, exist_ok=True)
            args.out_lock.write_text(json.dumps(lock_v2, indent=2, sort_keys=True) + "\n", encoding="utf-8")
        if args.out_manifest:
            if len(manifests) != 1:
                raise VersionIndexError("--out-manifest requires exactly one --profile")
            manifest = next(iter(manifests.values()))
            args.out_manifest.parent.mkdir(parents=True, exist_ok=True)
            args.out_manifest.write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n", encoding="utf-8")
        print(json.dumps({"profiles": sorted(manifests.keys()), "out_lock": str(args.out_lock or ""), "out_manifest": str(args.out_manifest or "")}, indent=2))
        return 0
    except (VersionIndexError, OSError, json.JSONDecodeError) as exc:
        print(f"version_index: error: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
