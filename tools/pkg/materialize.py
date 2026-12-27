#!/usr/bin/env python3
"""Materialize locked external package outputs into the shared cache and a stage tree.

For a lock entry with source "external" this tool:
  1. resolves the package outputs with tools/pkg/plan.py;
  2. on cache hits, verifies and extracts the content-addressed output objects;
  3. on cache misses, requires an explicit PACKAGES_DIR checkout, invokes the
     recipe repository's independent build.py with the selected minimal SDK,
     verifies the candidate against the lock, stores the deterministic output
     archives in the shared cache, and extracts them;
  4. publishes the stage tree atomically only after every output succeeds.

There is no implicit fallback to legacy thirdparty sources.  Cache hits work
offline without a recipe checkout or SDK access.
"""

from __future__ import annotations

import argparse
import hashlib
import io
import json
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.error
import urllib.request
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.pkg.cache import Cache, CacheError  # noqa: E402
from tools.pkg.plan import (  # noqa: E402
    OUTPUT_DOMAINS,
    LockError,
    OfflineMissingError,
    PlanError,
    is_version_lock,
    load_lock,
    output_cache_context,
    package_workspace_state,
    resolve,
)
from tools.pkg.version_index import (  # noqa: E402
    VersionIndexError,
    resolve_version_record,
)


class MaterializeError(RuntimeError):
    pass


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _default_remote_store() -> str | None:
    if os.environ.get("OS01_PKG_NO_REMOTE") == "1":
        return None
    env_url = os.environ.get("OS01_PKG_STORE_URL", "").strip()
    if env_url:
        return env_url.rstrip("/")
    policy_path = ROOT / "config" / "ospkg" / "release-policy.json"
    if policy_path.is_file():
        try:
            policy = json.loads(policy_path.read_text(encoding="utf-8"))
            url = (policy.get("store") or {}).get("url")
            if isinstance(url, str) and url.strip():
                return url.strip().rstrip("/")
        except (OSError, json.JSONDecodeError):
            pass
    return None


def _fetch_remote_object(store_url: str, digest: str, expected_size: int) -> bytes:
    url = f"{store_url.rstrip('/')}/pkg-cache/objects/sha256/{digest}"
    req = urllib.request.Request(url, method="GET")
    try:
        with urllib.request.urlopen(req, timeout=120) as resp:
            data = resp.read()
    except urllib.error.HTTPError as exc:
        raise MaterializeError(
            f"remote pkg-cache object missing ({url}, HTTP {exc.code}); "
            "run os01-packages incremental build or pass PACKAGES_DIR=<os01-packages> to build from source"
        ) from exc
    except urllib.error.URLError as exc:
        raise MaterializeError(f"remote pkg-cache fetch failed ({url}): {exc}") from exc
    actual_sha = _sha256_bytes(data)
    if actual_sha != digest:
        raise MaterializeError(
            f"remote pkg-cache digest mismatch for {url}: expected {digest}, got {actual_sha}"
        )
    if len(data) != expected_size:
        raise MaterializeError(
            f"remote pkg-cache size mismatch for {url}: expected {expected_size}, got {len(data)}"
        )
    return data


def _canonical(data: Any) -> bytes:
    return json.dumps(data, sort_keys=True, separators=(",", ":"), ensure_ascii=False).encode("utf-8")


def _context(target_entry: dict[str, Any], variant: str, mode: str) -> dict[str, str]:
    return {
        "target": target_entry["target"],
        "abi": target_entry["abi"],
        "variant": variant,
        "mode": mode,
        "platform": target_entry["platform"],
    }


def _output_context(
    target_entry: dict[str, Any], variant: str, mode: str, output: dict[str, Any]
) -> dict[str, str]:
    return output_cache_context(target_entry, variant, mode, output.get("domain", "target"))


def _build_output_tar(staging_root: Path, output_name: str, files: list[dict[str, Any]]) -> bytes:
    entries: list[tuple[str, bytes, int]] = []
    for spec in files:
        stage = spec.get("stage")
        if not isinstance(stage, str):
            raise MaterializeError(f"candidate output {output_name} file missing stage path")
        source = staging_root / stage
        if not source.is_file():
            raise MaterializeError(f"candidate file missing: {source}")
        data = source.read_bytes()
        expected_sha = spec.get("sha256")
        if not isinstance(expected_sha, str) or _sha256_bytes(data) != expected_sha:
            raise MaterializeError(
                f"candidate file digest mismatch for {stage}: expected {expected_sha}, got {_sha256_bytes(data)}"
            )
        if "size" in spec and spec["size"] != len(data):
            raise MaterializeError(f"candidate file size mismatch for {stage}")
        mode_spec = spec.get("mode", "0644")
        try:
            mode = int(mode_spec, 8)
        except (TypeError, ValueError) as exc:
            raise MaterializeError(f"invalid mode {mode_spec!r} for {stage}") from exc
        dest = spec.get("path")
        if not isinstance(dest, str) or not dest.startswith("/") or ".." in Path(dest).parts:
            raise MaterializeError(f"candidate output {output_name} has invalid path {dest!r}")
        entries.append((dest.lstrip("/"), data, mode))
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w", format=tarfile.USTAR_FORMAT) as tar:
        for name, data, mode in sorted(entries, key=lambda item: item[0]):
            info = tarfile.TarInfo(name=name)
            info.size = len(data)
            info.mtime = 0
            info.mode = mode
            info.uid = 0
            info.gid = 0
            info.uname = ""
            info.gname = ""
            tar.addfile(info, io.BytesIO(data))
    return buf.getvalue()


def _extract_output_tar(data: bytes, dest: Path) -> None:
    dest.mkdir(parents=True, exist_ok=True)
    try:
        with tarfile.open(fileobj=io.BytesIO(data), mode="r:") as tar:
            for member in tar.getmembers():
                if not member.isfile():
                    raise MaterializeError(f"cached object contains non-regular member: {member.name}")
                name = member.name
                if name.startswith("/") or "\\" in name or ".." in Path(name).parts:
                    raise MaterializeError(f"cached object member escapes output root: {name}")
                target = dest / name
                target.parent.mkdir(parents=True, exist_ok=True)
                extracted = tar.extractfile(member)
                if extracted is None:
                    raise MaterializeError(f"cannot read cached object member: {name}")
                target.write_bytes(extracted.read())
                os.chmod(target, member.mode & 0o777 or 0o644)
    except tarfile.TarError as exc:
        raise MaterializeError(f"invalid cached output archive: {exc}") from exc


def _is_github_ci() -> bool:
    return os.environ.get("GITHUB_ACTIONS", "").lower() == "true"


def _validate_candidate(
    candidate_dir: Path,
    *,
    package: str,
    pkg_entry: dict[str, Any],
    target_entry: dict[str, Any],
    override_changed: bool,
    allow_sdk_mismatch: bool = False,
) -> tuple[dict[str, Any], dict[str, bytes]]:
    manifest_path = candidate_dir / "candidate.json"
    if not manifest_path.is_file():
        raise MaterializeError(f"package builder produced no candidate.json: {manifest_path}")
    try:
        candidate = json.loads(manifest_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise MaterializeError(f"cannot read candidate.json: {exc}") from exc
    if candidate.get("name") != package:
        raise MaterializeError(f"candidate package mismatch: expected {package}, got {candidate.get('name')!r}")
    if candidate.get("version") != pkg_entry["version"] or candidate.get("revision") != pkg_entry["revision"]:
        raise MaterializeError(
            f"candidate identity mismatch for {package}: expected {pkg_entry['version']} rev {pkg_entry['revision']}, "
            f"got {candidate.get('version')} rev {candidate.get('revision')}"
        )
    if candidate.get("target") != target_entry["target"] or candidate.get("abi") != target_entry["abi"]:
        raise MaterializeError(
            f"candidate target/abi mismatch for {package}: expected {target_entry['target']}/{target_entry['abi']}, "
            f"got {candidate.get('target')}/{candidate.get('abi')}"
        )
    cand_sdk = candidate.get("sdk")
    if not isinstance(cand_sdk, dict) or cand_sdk.get("archive_sha256") != target_entry["sdk_sha256"]:
        if not allow_sdk_mismatch:
            raise MaterializeError(
                f"candidate SDK digest mismatch for {package}: expected {target_entry['sdk_sha256']}, "
                f"got {cand_sdk.get('archive_sha256') if isinstance(cand_sdk, dict) else None}"
            )
        print(
            f"materialize: WARNING: ignoring candidate SDK digest mismatch for {package} (non-CI local build)",
            file=sys.stderr,
        )
    if not override_changed:
        if candidate.get("recipe_digest") != pkg_entry["recipe_digest"]:
            raise MaterializeError(
                f"candidate recipe digest mismatch for {package}: lock {pkg_entry['recipe_digest']} "
                f"!= candidate {candidate.get('recipe_digest')}"
            )
        source = candidate.get("source")
        if not isinstance(source, dict):
            raise MaterializeError("candidate missing source object")
        actual_source_digest = _sha256_bytes(_canonical(source))
        if actual_source_digest != pkg_entry["source_digest"]:
            raise MaterializeError(
                f"candidate source digest mismatch for {package}: lock {pkg_entry['source_digest']} "
                f"!= candidate {actual_source_digest}"
            )

    staging_root = candidate_dir / "staging"
    outputs = candidate.get("outputs")
    if not isinstance(outputs, dict):
        raise MaterializeError("candidate missing outputs object")
    locked_names = set(pkg_entry["outputs"])
    if set(outputs) != locked_names:
        raise MaterializeError(
            f"candidate outputs differ from lock for {package}: lock {sorted(locked_names)}, candidate {sorted(outputs)}"
        )
    tar_bytes: dict[str, bytes] = {}
    for out_name, out_entry in outputs.items():
        files = out_entry.get("files")
        if not isinstance(files, list) or not files:
            raise MaterializeError(f"candidate output {out_name} has no files")
        tar = _build_output_tar(staging_root, out_name, files)
        actual_digest = _sha256_bytes(tar)
        declared_digest = out_entry.get("digest")
        if actual_digest != declared_digest:
            raise MaterializeError(
                f"candidate output digest mismatch for {package}:{out_name}: declared {declared_digest}, "
                f"computed {actual_digest}"
            )
        lock_out = pkg_entry["outputs"][out_name]
        cand_domain = out_entry.get("domain", "target")
        lock_domain = lock_out.get("domain", "target")
        if cand_domain not in OUTPUT_DOMAINS or cand_domain != lock_domain:
            raise MaterializeError(
                f"output domain mismatch for {package}:{out_name}: lock {lock_domain} != candidate {cand_domain}"
            )
        if not override_changed and not allow_sdk_mismatch:
            if actual_digest != lock_out["digest"]:
                raise MaterializeError(
                    f"locked output digest mismatch for {package}:{out_name}: lock {lock_out['digest']} "
                    f"!= candidate {actual_digest} (update the lock explicitly; refusing implicit fallback)"
                )
            if len(tar) != lock_out["size"]:
                raise MaterializeError(
                    f"locked output size mismatch for {package}:{out_name}: lock {lock_out['size']} != candidate {len(tar)}"
                )
        tar_bytes[out_name] = tar
    return candidate, tar_bytes


def _validate_candidate_v3(
    candidate_dir: Path,
    *,
    package: str,
    pinned_version: str,
    declared_outputs: dict[str, Any] | None,
    target_entry: dict[str, Any],
) -> tuple[dict[str, Any], dict[str, bytes]]:
    manifest_path = candidate_dir / "candidate.json"
    if not manifest_path.is_file():
        raise MaterializeError(f"package builder produced no candidate.json: {manifest_path}")
    try:
        candidate = json.loads(manifest_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise MaterializeError(f"cannot read candidate.json: {exc}") from exc
    if candidate.get("name") != package:
        raise MaterializeError(f"candidate package mismatch: expected {package}, got {candidate.get('name')!r}")
    if candidate.get("version") != pinned_version:
        raise MaterializeError(
            f"candidate version mismatch for {package}: lock {pinned_version!r} != candidate {candidate.get('version')!r}"
        )
    if candidate.get("target") != target_entry["target"] or candidate.get("abi") != target_entry["abi"]:
        raise MaterializeError(
            f"candidate target/abi mismatch for {package}: expected {target_entry['target']}/{target_entry['abi']}, "
            f"got {candidate.get('target')}/{candidate.get('abi')}"
        )
    staging_root = candidate_dir / "staging"
    outputs = candidate.get("outputs")
    if not isinstance(outputs, dict) or not outputs:
        raise MaterializeError("candidate missing outputs object")
    if declared_outputs:
        locked_names = set(declared_outputs)
        if set(outputs) != locked_names:
            raise MaterializeError(
                f"candidate outputs differ from lock for {package}: lock {sorted(locked_names)}, candidate {sorted(outputs)}"
            )
    tar_bytes: dict[str, bytes] = {}
    for out_name, out_entry in outputs.items():
        files = out_entry.get("files")
        if not isinstance(files, list) or not files:
            raise MaterializeError(f"candidate output {out_name} has no files")
        tar = _build_output_tar(staging_root, out_name, files)
        actual_digest = _sha256_bytes(tar)
        declared_digest = out_entry.get("digest")
        if actual_digest != declared_digest:
            raise MaterializeError(
                f"candidate output digest mismatch for {package}:{out_name}: declared {declared_digest}, "
                f"computed {actual_digest}"
            )
        cand_domain = out_entry.get("domain", "target")
        if declared_outputs and out_name in declared_outputs:
            lock_domain = declared_outputs[out_name].get("domain", "target")
            if cand_domain not in OUTPUT_DOMAINS or cand_domain != lock_domain:
                raise MaterializeError(
                    f"output domain mismatch for {package}:{out_name}: lock {lock_domain} != candidate {cand_domain}"
                )
        tar_bytes[out_name] = tar
    return candidate, tar_bytes


def _materialize_v3(args: argparse.Namespace, lock: dict[str, Any]) -> dict[str, Any]:
    profile = args.profile
    if profile not in lock["targets"]:
        raise MaterializeError(f"lock has no target {profile!r}")
    target_entry = lock["targets"][profile]
    ext_pkgs = lock["packages"]
    if args.package not in ext_pkgs:
        raise MaterializeError(f"package {args.package!r} is not in format 3 version lock")
    pkg_spec = ext_pkgs[args.package]
    pinned_version = pkg_spec["version"]
    declared_outputs = pkg_spec.get("outputs")
    variant = args.variant or target_entry.get("variant", "normal")
    mode = args.mode or target_entry.get("mode", "release")
    cache = Cache(args.cache) if args.cache else Cache()
    packages_dir = Path(args.packages_dir).resolve() if args.packages_dir else None

    stage_dir = Path(args.stage_dir).resolve()
    stage_dir.parent.mkdir(parents=True, exist_ok=True)
    temp_stage = Path(tempfile.mkdtemp(prefix=f".{args.package}.stage.", dir=stage_dir.parent))
    temp_build: Path | None = None
    try:
        result_outputs: dict[str, Any] = {}
        recipe_commit = ""
        recipe_digest = ""
        revision = 1
        override_meta = None
        pointer_origin: str | None = None

        prebuilt = None
        cand_root = getattr(args, "candidate_dir", None)
        if cand_root is not None:
            cand_root = Path(cand_root).resolve()
            if (cand_root / "candidate.json").is_file():
                prebuilt = cand_root
            elif cand_root.is_dir():
                for probe in sorted(cand_root.rglob("candidate.json")):
                    try:
                        probe_doc = json.loads(probe.read_text(encoding="utf-8"))
                    except (OSError, json.JSONDecodeError):
                        continue
                    if isinstance(probe_doc, dict) and probe_doc.get("name") == args.package:
                        prebuilt = probe.parent
                        break
            if prebuilt is None:
                raise MaterializeError(
                    f"candidate directory {cand_root} contains no candidate.json for {args.package!r}"
                )

        if prebuilt is not None:
            candidate, tar_bytes = _validate_candidate_v3(
                prebuilt,
                package=args.package,
                pinned_version=pinned_version,
                declared_outputs=declared_outputs,
                target_entry=target_entry,
            )
            recipe_commit = candidate.get("recipe_commit", "")
            recipe_digest = candidate.get("recipe_digest", "")
            revision = int(candidate.get("revision", 1))
            for out_name, tar in sorted(tar_bytes.items()):
                digest = _sha256_bytes(tar)
                out_meta = candidate["outputs"][out_name]
                out_context = _output_context(target_entry, variant, mode, out_meta)
                cache.put(digest, tar, context=out_context)
                _extract_output_tar(tar, temp_stage / out_name)
                result_outputs[out_name] = {
                    "digest": digest,
                    "size": len(tar),
                    "origin": "candidate",
                }
        elif packages_dir is not None:
            if not (packages_dir / "build.py").is_file() or not (packages_dir / "packages" / args.package / "recipe.json").is_file():
                raise MaterializeError(
                    f"PACKAGES_DIR {packages_dir} does not contain build.py and packages/{args.package}/recipe.json"
                )
            if not args.sdk_json:
                raise MaterializeError("building an external package requires --sdk-json")
            sdk_path = Path(args.sdk_json).resolve()
            if not sdk_path.is_file():
                raise MaterializeError(f"SDK manifest not found: {sdk_path}; run make pkg-sdk first")
            try:
                sdk = json.loads(sdk_path.read_text(encoding="utf-8"))
            except (OSError, json.JSONDecodeError) as exc:
                raise MaterializeError(f"cannot read SDK manifest: {exc}") from exc
            if sdk.get("target") != target_entry["target"] or sdk.get("abi") != target_entry["abi"]:
                raise MaterializeError(
                    f"SDK target/abi mismatch: lock {target_entry['target']}/{target_entry['abi']}, "
                    f"SDK {sdk.get('target')}/{sdk.get('abi')}"
                )
            temp_build = Path(tempfile.mkdtemp(prefix=f".{args.package}.pbuild.", dir=stage_dir.parent))
            candidate_dir = temp_build / "candidate"
            cmd = [
                sys.executable,
                str(packages_dir / "build.py"),
                "--sdk",
                str(sdk_path),
                "--package",
                args.package,
                "--packages-root",
                str(packages_dir / "packages"),
                "--output-dir",
                str(candidate_dir),
            ]
            sources_dir = args.sources_dir or os.environ.get("OS01_PKG_SOURCES")
            if sources_dir:
                cmd += ["--sources-dir", str(Path(sources_dir).resolve())]
            source_dir = args.source_dir or os.environ.get("OS01_PKG_SOURCE_DIR")
            if source_dir:
                cmd += ["--source-dir", str(Path(source_dir).resolve())]
            proc = subprocess.run(cmd, capture_output=True, text=True, timeout=1800)
            if proc.returncode != 0:
                detail = (proc.stdout + "\n" + proc.stderr).strip()
                raise MaterializeError(f"recipe builder failed for {args.package}:\n{detail}")
            candidate, tar_bytes = _validate_candidate_v3(
                candidate_dir,
                package=args.package,
                pinned_version=pinned_version,
                declared_outputs=declared_outputs,
                target_entry=target_entry,
            )
            recipe_commit = candidate.get("recipe_commit", "")
            recipe_digest = candidate.get("recipe_digest", "")
            revision = int(candidate.get("revision", 1))
            state = package_workspace_state(packages_dir)
            override_meta = {
                "commit": state.get("commit"),
                "dirty": state.get("dirty"),
                "worktree_digest": state.get("worktree_digest"),
                "recipe_digest": recipe_digest,
            }
            for out_name, tar in sorted(tar_bytes.items()):
                digest = _sha256_bytes(tar)
                _extract_output_tar(tar, temp_stage / out_name)
                result_outputs[out_name] = {
                    "digest": digest,
                    "size": len(tar),
                    "origin": "override",
                }
        else:
            remote_store = getattr(args, "remote_store", None)
            if remote_store is None:
                remote_store = _default_remote_store()
            try:
                rec, pointer_origin = resolve_version_record(
                    store_url=remote_store,
                    profile=profile,
                    package=args.package,
                    version=pinned_version,
                    cache_root=cache.root,
                    target_entry=target_entry,
                    offline=bool(args.offline),
                )
            except VersionIndexError as exc:
                raise MaterializeError(str(exc)) from exc
            recipe_commit = rec.get("recipe_commit", "")
            recipe_digest = rec.get("recipe_digest", "")
            revision = int(rec.get("revision", 1))
            rec_outputs = rec["outputs"]
            out_names = sorted(declared_outputs.keys()) if declared_outputs else sorted(rec_outputs.keys())
            for out_name in out_names:
                if out_name not in rec_outputs:
                    raise MaterializeError(
                        f"by-version record for {profile}/{args.package}@{pinned_version} missing output {out_name!r}"
                    )
                rec_out = rec_outputs[out_name]
                out_context = _output_context(target_entry, variant, mode, rec_out)
                digest = rec_out["digest"]
                expected_size = int(rec_out["size"])
                data = cache.get(digest, out_context)
                origin = "cache"
                if data is None:
                    if args.offline:
                        raise MaterializeError(
                            f"offline mode: cached object {digest} missing for {args.package}:{out_name}"
                        )
                    if not remote_store:
                        raise MaterializeError(
                            f"package {args.package!r} missing cached object {digest} and no remote store is configured"
                        )
                    data = _fetch_remote_object(remote_store, digest, expected_size)
                    cache.put(digest, data, context=out_context)
                    origin = "remote-cache"
                elif len(data) != expected_size:
                    raise MaterializeError(
                        f"cache object size mismatch for {args.package}:{out_name}: expected {expected_size}, got {len(data)}"
                    )
                _extract_output_tar(data, temp_stage / out_name)
                result_outputs[out_name] = {
                    "digest": digest,
                    "size": len(data),
                    "origin": origin,
                }

        metadata = {
            "format": 1,
            "package": args.package,
            "version": pinned_version,
            "revision": revision,
            "profile": profile,
            "target": target_entry["target"],
            "abi": target_entry["abi"],
            "outputs": result_outputs,
            "recipe_commit": recipe_commit,
            "recipe_digest": recipe_digest,
            "pointer_origin": pointer_origin,
            "override": override_meta,
            "cache": str(cache.root),
        }
        (temp_stage / "materialize.json").write_text(
            json.dumps(metadata, indent=2, sort_keys=True) + "\n", encoding="utf-8"
        )
        if stage_dir.exists():
            shutil.rmtree(stage_dir)
        os.replace(temp_stage, stage_dir)
        return metadata
    finally:
        if temp_build is not None:
            shutil.rmtree(temp_build, ignore_errors=True)
        if temp_stage.exists():
            shutil.rmtree(temp_stage, ignore_errors=True)


def materialize(args: argparse.Namespace) -> dict[str, Any]:
    lock = load_lock(Path(args.lock))
    if is_version_lock(lock):
        return _materialize_v3(args, lock)
    profile = args.profile
    if profile not in lock["targets"]:
        raise MaterializeError(f"lock has no target {profile!r}")
    target_entry = lock["targets"][profile]
    packages = target_entry["packages"]
    if args.package not in packages:
        raise MaterializeError(f"package {args.package!r} is not in lock target {profile!r}")
    pkg_entry = packages[args.package]
    if pkg_entry["source"] != "external":
        raise MaterializeError(
            f"package {args.package!r} has source {pkg_entry['source']!r}; materialize only handles external recipes"
        )
    outputs = list(pkg_entry["outputs"])
    variant = args.variant or target_entry.get("variant", "normal")
    mode = args.mode or target_entry.get("mode", "release")
    cache = Cache(args.cache) if args.cache else Cache()

    packages_dir = Path(args.packages_dir).resolve() if args.packages_dir else None
    # Materialize only this package's outputs: runtime edges belong to image
    # composition and must not make an otherwise cached output look buildable.
    overrides: dict[str, Any] = {
        "cache": cache,
        "offline": bool(args.offline),
        "variant": variant,
        "mode": mode,
        "follow_runtime": False,
    }
    if packages_dir is not None:
        overrides["packages_dir"] = packages_dir
    if args.snapshot_store:
        overrides["snapshot_store"] = args.snapshot_store
    try:
        plan = resolve(outputs, profile, lock, overrides)
    except OfflineMissingError as exc:
        raise MaterializeError(str(exc)) from exc
    except (PlanError, CacheError) as exc:
        raise MaterializeError(str(exc)) from exc

    own_outputs = set(outputs)
    override_changed = any(
        item["action"] == "build"
        and item["name"] in own_outputs
        and "local recipe override" in item["reason"]
        for item in plan
    )
    needs_build = any(
        item["action"] != "hit" for item in plan if item["name"] in own_outputs
    )

    stage_dir = Path(args.stage_dir).resolve()
    stage_dir.parent.mkdir(parents=True, exist_ok=True)
    temp_stage = Path(tempfile.mkdtemp(prefix=f".{args.package}.stage.", dir=stage_dir.parent))
    temp_build: Path | None = None
    try:
        result_outputs: dict[str, Any] = {}
        recipe_commit = target_entry["recipes_commit"]
        recipe_digest = pkg_entry["recipe_digest"]
        override_meta = None

        if not needs_build:
            for out_name in outputs:
                lock_out = pkg_entry["outputs"][out_name]
                out_context = _output_context(target_entry, variant, mode, lock_out)
                data = cache.get(lock_out["digest"], out_context)
                if data is None:
                    raise MaterializeError(
                        f"cache object disappeared while materializing {args.package}:{out_name}"
                    )
                if len(data) != lock_out["size"]:
                    raise MaterializeError(
                        f"cache object size mismatch for {args.package}:{out_name}: expected {lock_out['size']}, got {len(data)}"
                    )
                _extract_output_tar(data, temp_stage / out_name)
                result_outputs[out_name] = {
                    "digest": lock_out["digest"],
                    "size": len(data),
                    "origin": "cache",
                }
        else:
            prebuilt = None
            cand_root = getattr(args, "candidate_dir", None)
            if cand_root is not None:
                cand_root = Path(cand_root).resolve()
                if (cand_root / "candidate.json").is_file():
                    prebuilt = cand_root
                elif cand_root.is_dir():
                    for probe in sorted(cand_root.rglob("candidate.json")):
                        try:
                            probe_doc = json.loads(probe.read_text(encoding="utf-8"))
                        except (OSError, json.JSONDecodeError):
                            continue
                        if isinstance(probe_doc, dict) and probe_doc.get("name") == args.package:
                            prebuilt = probe.parent
                            break
                if prebuilt is None:
                    raise MaterializeError(
                        f"candidate directory {cand_root} contains no candidate.json for {args.package!r}"
                    )
            if prebuilt is not None:
                candidate, tar_bytes = _validate_candidate(
                    prebuilt,
                    package=args.package,
                    pkg_entry=pkg_entry,
                    target_entry=target_entry,
                    override_changed=override_changed,
                )
                recipe_commit = candidate.get("recipe_commit", recipe_commit)
                recipe_digest = candidate.get("recipe_digest", recipe_digest)
                for out_name in outputs:
                    tar = tar_bytes[out_name]
                    digest = _sha256_bytes(tar)
                    out_context = _output_context(target_entry, variant, mode, pkg_entry["outputs"][out_name])
                    if not override_changed:
                        cache.put(digest, tar, context=out_context)
                    _extract_output_tar(tar, temp_stage / out_name)
                    result_outputs[out_name] = {
                        "digest": digest,
                        "size": len(tar),
                        "origin": "candidate",
                    }
            elif packages_dir is None and not args.offline and not override_changed:
                remote_store = getattr(args, "remote_store", None)
                if remote_store is None:
                    remote_store = _default_remote_store()
                if not remote_store:
                    raise MaterializeError(
                        f"package {args.package!r} needs a build (missing cached output) and no remote pkg-cache store "
                        "or PACKAGES_DIR is configured"
                    )
                for out_name in outputs:
                    lock_out = pkg_entry["outputs"][out_name]
                    out_context = _output_context(target_entry, variant, mode, lock_out)
                    data = cache.get(lock_out["digest"], out_context)
                    origin = "cache"
                    if data is None:
                        data = _fetch_remote_object(remote_store, lock_out["digest"], lock_out["size"])
                        cache.put(lock_out["digest"], data, context=out_context)
                        origin = "remote-cache"
                    _extract_output_tar(data, temp_stage / out_name)
                    result_outputs[out_name] = {
                        "digest": lock_out["digest"],
                        "size": len(data),
                        "origin": origin,
                    }
            else:
                if packages_dir is None:
                    raise MaterializeError(
                        f"package {args.package!r} needs a build (missing cached output) but PACKAGES_DIR is not set; "
                        "refusing implicit fallback to legacy inputs"
                    )
                if not (packages_dir / "build.py").is_file() or not (packages_dir / "packages" / args.package / "recipe.json").is_file():
                    raise MaterializeError(
                        f"PACKAGES_DIR {packages_dir} does not contain build.py and packages/{args.package}/recipe.json"
                    )
                if not args.sdk_json:
                    raise MaterializeError("building an external package requires --sdk-json")
                sdk_path = Path(args.sdk_json).resolve()
                if not sdk_path.is_file():
                    raise MaterializeError(f"SDK manifest not found: {sdk_path}; run make pkg-sdk first")
                try:
                    sdk = json.loads(sdk_path.read_text(encoding="utf-8"))
                except (OSError, json.JSONDecodeError) as exc:
                    raise MaterializeError(f"cannot read SDK manifest: {exc}") from exc
                if sdk.get("target") != target_entry["target"] or sdk.get("abi") != target_entry["abi"]:
                    raise MaterializeError(
                        f"SDK target/abi mismatch: lock {target_entry['target']}/{target_entry['abi']}, "
                        f"SDK {sdk.get('target')}/{sdk.get('abi')}"
                    )
                sdk_mismatch = sdk.get("archive_sha256") != target_entry["sdk_sha256"]
                if sdk_mismatch:
                    if _is_github_ci():
                        raise MaterializeError(
                            f"SDK digest mismatch: lock sdk_sha256={target_entry['sdk_sha256']}, "
                            f"SDK archive_sha256={sdk.get('archive_sha256')}; building with a different SDK is refused"
                        )
                    print(
                        f"materialize: WARNING: SDK digest mismatch for {args.package} "
                        f"(lock={target_entry['sdk_sha256'][:12]}..., local={str(sdk.get('archive_sha256'))[:12]}...); "
                        "continuing because GITHUB_ACTIONS is not true",
                        file=sys.stderr,
                    )
                temp_build = Path(tempfile.mkdtemp(prefix=f".{args.package}.pbuild.", dir=stage_dir.parent))
                candidate_dir = temp_build / "candidate"
                cmd = [
                    sys.executable,
                    str(packages_dir / "build.py"),
                    "--sdk",
                    str(sdk_path),
                    "--package",
                    args.package,
                    "--packages-root",
                    str(packages_dir / "packages"),
                    "--output-dir",
                    str(candidate_dir),
                ]
                sources_dir = args.sources_dir or os.environ.get("OS01_PKG_SOURCES")
                if sources_dir:
                    cmd += ["--sources-dir", str(Path(sources_dir).resolve())]
                source_dir = args.source_dir or os.environ.get("OS01_PKG_SOURCE_DIR")
                if source_dir:
                    cmd += ["--source-dir", str(Path(source_dir).resolve())]
                proc = subprocess.run(cmd, capture_output=True, text=True, timeout=1800)
                if proc.returncode != 0:
                    detail = (proc.stdout + "\n" + proc.stderr).strip()
                    raise MaterializeError(f"recipe builder failed for {args.package}:\n{detail}")
                candidate, tar_bytes = _validate_candidate(
                    candidate_dir,
                    package=args.package,
                    pkg_entry=pkg_entry,
                    target_entry=target_entry,
                    override_changed=override_changed,
                    allow_sdk_mismatch=sdk_mismatch,
                )
                recipe_commit = candidate.get("recipe_commit", recipe_commit)
                recipe_digest = candidate.get("recipe_digest", recipe_digest)
                if override_changed:
                    state = package_workspace_state(packages_dir)
                    override_meta = {
                        "commit": state.get("commit"),
                        "dirty": state.get("dirty"),
                        "worktree_digest": state.get("worktree_digest"),
                        "recipe_digest": recipe_digest,
                    }
                for out_name in outputs:
                    tar = tar_bytes[out_name]
                    digest = _sha256_bytes(tar)
                    out_context = _output_context(target_entry, variant, mode, pkg_entry["outputs"][out_name])
                    if not override_changed:
                        cache.put(digest, tar, context=out_context)
                    _extract_output_tar(tar, temp_stage / out_name)
                    result_outputs[out_name] = {
                        "digest": digest,
                        "size": len(tar),
                        "origin": "override" if override_changed else "built",
                    }

        metadata = {
            "format": 1,
            "package": args.package,
            "version": pkg_entry["version"],
            "revision": pkg_entry["revision"],
            "profile": profile,
            "target": target_entry["target"],
            "abi": target_entry["abi"],
            "outputs": result_outputs,
            "recipe_commit": recipe_commit,
            "recipe_digest": recipe_digest,
            "override": override_meta,
            "cache": str(cache.root),
        }
        (temp_stage / "materialize.json").write_text(
            json.dumps(metadata, indent=2, sort_keys=True) + "\n", encoding="utf-8"
        )
        if stage_dir.exists():
            shutil.rmtree(stage_dir)
        os.replace(temp_stage, stage_dir)
        return metadata
    finally:
        if temp_build is not None:
            shutil.rmtree(temp_build, ignore_errors=True)
        if temp_stage.exists():
            shutil.rmtree(temp_stage, ignore_errors=True)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--profile", required=True)
    parser.add_argument("--lock", type=Path, default=ROOT / "config" / "packages.lock")
    parser.add_argument("--package", required=True)
    parser.add_argument("--stage-dir", required=True, type=Path)
    parser.add_argument("--sdk-json", type=Path, default=None)
    parser.add_argument("--packages-dir", type=Path, default=None)
    parser.add_argument("--sources-dir", type=Path, default=None)
    parser.add_argument("--source-dir", type=Path, default=None)
    parser.add_argument("--candidate-dir", type=Path, default=None)
    parser.add_argument("--cache", type=Path, default=None)
    parser.add_argument("--snapshot-store", type=Path, default=None)
    parser.add_argument("--variant", default=None)
    parser.add_argument("--mode", default=None)
    parser.add_argument("--offline", action="store_true")
    parser.add_argument("--remote-store", default=None)
    args = parser.parse_args(argv)
    try:
        metadata = materialize(args)
    except (MaterializeError, LockError, PlanError, CacheError, OSError) as exc:
        print(f"materialize: ERROR: {exc}", file=sys.stderr)
        return 1
    origins = ", ".join(
        f"{name}={out['origin']}:{out['digest'][:12]}" for name, out in metadata["outputs"].items()
    )
    print(f"  [pkg-materialize] {args.package} {metadata['version']} rev {metadata['revision']}: {origins}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
