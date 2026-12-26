#!/usr/bin/env python3
"""Package lock resolution and explain planning for ospkg v2.

The resolver is metadata-only unless it is asked to verify a local cache or a
local snapshot object.  It never downloads or builds anything.  The public
entry point is:

    resolve(roots, target, lock, overrides=None) -> list[dict]

Every returned entry is in dependency-first (topological) order and carries at
least name, action, reason and digest.  Actions are "hit" (verified cache
object), "fetch" (locked object from the snapshot store) and "build" (local
override changed or locked input is unavailable and must be rebuilt).

Objects are isolated by a cache context containing target, abi, variant, mode
and platform.  A cache object with a different context is a miss, never a hit.
"""

from __future__ import annotations

import argparse
import hashlib
import io
import json
import os
import re
import subprocess
import sys
import tarfile
from pathlib import Path
from typing import Any, Iterable

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.pkg.cache import Cache, CacheError, CONTEXT_KEYS  # noqa: E402

SHA_RE = re.compile(r"^[0-9a-f]{64}$")
COMMIT_RE = re.compile(r"^[0-9a-f]{40}$")
PATCH_RE = re.compile(r"^(\d+)-")
OUTPUT_DOMAINS = ("target", "host", "noarch")
ALLOWED_CHANNELS = ("local", "testing", "stable")
ALLOWED_SOURCES = ("legacy", "external", "native")
ALLOWED_ACTIONS = ("hit", "fetch", "build", "missing")


class PlanError(RuntimeError):
    pass


class LockError(PlanError):
    pass


class DigestError(PlanError):
    pass


class OfflineMissingError(PlanError):
    def __init__(self, missing: list[dict], plan: list[dict] | None = None, cache_root: str | None = None):
        self.missing = missing
        self.plan = plan or []
        self.cache_root = cache_root
        lines = [f"offline: {len(missing)} locked artifact(s) missing from cache"]
        if cache_root:
            lines[0] += f" ({cache_root})"
        for item in missing:
            chain = " -> ".join(item.get("chain") or [item["name"]])
            lines.append(
                f"  - {item['name']} {item.get('version', '?')} rev {item.get('revision', '?')} "
                f"sha256:{item['digest']} chain: {chain}"
            )
            if item.get("prepare"):
                lines.append(f"    prepare: {item['prepare']}")
        super().__init__("\n".join(lines))


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def _canonical(data: Any) -> bytes:
    return json.dumps(data, sort_keys=True, separators=(",", ":"), ensure_ascii=False).encode("utf-8")


def _read_json(path: Path, what: str) -> Any:
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise PlanError(f"cannot read {what} {path}: {exc}") from exc


def validate_digest(value: Any, field: str) -> str:
    if not isinstance(value, str) or not SHA_RE.fullmatch(value):
        raise DigestError(f"{field}: invalid sha256 digest {value!r}")
    return value


def validate_commit(value: Any, field: str) -> str:
    if not isinstance(value, str) or not COMMIT_RE.fullmatch(value):
        raise LockError(f"{field}: invalid git commit {value!r}")
    return value


def _validate_rel_path(value: Any, field: str) -> str:
    if not isinstance(value, str) or not value.strip():
        raise PlanError(f"{field}: path must be a non-empty string")
    if "\\" in value or value.startswith("/") or "\x00" in value:
        raise PlanError(f"{field}: path {value!r} escapes the package root")
    path = Path(value)
    if path.is_absolute() or any(part in ("", ".", "..") for part in path.parts):
        raise PlanError(f"{field}: path {value!r} escapes the package root")
    return path.as_posix()


# ── Recipe digest (mirrors the deterministic P export format) ──────────────

def _validate_source_json(package_dir: Path, recipe: dict[str, Any]) -> None:
    source_path = package_dir / "source.json"
    if not source_path.is_file():
        raise PlanError("source.json is missing")
    data = _read_json(source_path, "source.json")
    if data.get("name") != recipe.get("name"):
        raise PlanError(
            f"source.json name {data.get('name')!r} does not match recipe {recipe.get('name')!r}"
        )
    src = data.get("source")
    if not isinstance(src, dict):
        raise PlanError("source.json source must be an object")
    kind = src.get("kind")
    if kind == "archive":
        digest = src.get("sha256")
        validate_digest(digest, "source.json archive sha256")
        expected = recipe.get("source_sha256")
        if expected is None:
            raise PlanError("archive recipe must declare source_sha256")
        validate_digest(expected, "recipe source_sha256")
        if expected != digest:
            raise PlanError(f"source archive digest mismatch: recipe {expected} != source.json {digest}")
    elif kind == "git":
        commit = src.get("commit")
        if not isinstance(commit, str) or not COMMIT_RE.fullmatch(commit):
            raise PlanError("source.json git commit is invalid")
    else:
        raise PlanError(f"unsupported source kind {kind!r}")


def _validate_patches(package_dir: Path, recipe: dict[str, Any]) -> None:
    patches = recipe.get("patches", [])
    if not isinstance(patches, list):
        raise PlanError("patches must be a list")
    seen: list[tuple[int, str]] = []
    for item in patches:
        if not isinstance(item, dict):
            raise PlanError("patch entry must be an object")
        rel = _validate_rel_path(item.get("file"), "patches.file")
        if not rel.startswith("patches/"):
            raise PlanError(f"patch {rel!r} must live under patches/")
        path = package_dir / rel
        if not path.is_file():
            raise PlanError(f"declared patch is missing: {rel}")
        digest = validate_digest(item.get("sha256"), f"patch {rel} sha256")
        actual = _sha256_file(path)
        if actual != digest:
            raise PlanError(f"patch digest mismatch for {rel}: recipe {digest} != file {actual}")
        match = PATCH_RE.match(path.name)
        if not match:
            raise PlanError(f"patch {rel!r} lacks an ascending numeric prefix")
        seen.append((int(match.group(1)), path.name))
    for (prev_num, prev_name), (num, name) in zip(seen, seen[1:]):
        if num <= prev_num:
            raise PlanError(f"patch order is not ascending: {prev_name} before {name}")


def _validate_outputs(recipe: dict[str, Any]) -> None:
    outputs = recipe.get("outputs")
    if not isinstance(outputs, list) or not outputs:
        raise PlanError("recipe must declare at least one output")
    names: set[str] = set()
    for out in outputs:
        if not isinstance(out, dict):
            raise PlanError("output entry must be an object")
        name = out.get("name")
        if not isinstance(name, str) or not name.strip():
            raise PlanError("output missing name")
        if name in names:
            raise PlanError(f"duplicate output name {name!r}")
        names.add(name)
        files = out.get("files")
        if not isinstance(files, list) or not files:
            raise PlanError(f"output {name!r} must declare files")
        domain = out.get("domain", "target")
        if domain not in OUTPUT_DOMAINS:
            raise PlanError(f"output {name!r} has invalid domain {domain!r}")
        for spec in files:
            if not isinstance(spec, dict):
                raise PlanError(f"output {name!r} file entry must be an object")
            _validate_rel_path(spec.get("from"), f"outputs[{name}].files.from")
            dest = spec.get("path")
            if not isinstance(dest, str) or not dest.startswith("/") or ".." in Path(dest).parts:
                raise PlanError(f"output {name!r} has invalid destination path {dest!r}")


def _validate_recipe(package_dir: Path, recipe: Any) -> dict[str, Any]:
    if not isinstance(recipe, dict):
        raise PlanError("recipe.json must be an object")
    name = recipe.get("name")
    if not isinstance(name, str) or name != package_dir.name:
        raise PlanError(f"recipe name {name!r} does not match package directory {package_dir.name!r}")
    if not isinstance(recipe.get("version"), str) or not recipe["version"].strip():
        raise PlanError("recipe missing version")
    revision = recipe.get("revision")
    if not isinstance(revision, int) or isinstance(revision, bool) or revision <= 0:
        raise PlanError("recipe revision must be a positive integer")
    sources = recipe.get("sources")
    if not isinstance(sources, list) or not sources:
        raise PlanError("recipe must declare sources")
    normalized = [_validate_rel_path(src, "sources") for src in sources]
    for required in ("source.json", "recipe.json", "build.mk"):
        if required not in normalized:
            raise PlanError(f"recipe sources must declare {required}")
    _validate_source_json(package_dir, recipe)
    _validate_patches(package_dir, recipe)
    _validate_outputs(recipe)
    return recipe


def _collect_recipe_files(package_dir: Path, recipe: dict[str, Any]) -> list[str]:
    declared: set[str] = set()
    for src in recipe["sources"]:
        rel = _validate_rel_path(src, "sources")
        path = package_dir / rel
        if path.is_symlink():
            raise PlanError(f"symlink not allowed in export sources: {rel}")
        if path.is_dir():
            for child in sorted(path.rglob("*")):
                if child.is_symlink():
                    raise PlanError(
                        "symlink not allowed in export sources: "
                        + child.relative_to(package_dir).as_posix()
                    )
                if child.is_file():
                    try:
                        child.resolve().relative_to(package_dir.resolve())
                    except ValueError as exc:
                        raise PlanError(f"path escapes package root: {rel}") from exc
                    declared.add(child.relative_to(package_dir).as_posix())
        elif path.is_file():
            try:
                path.resolve().relative_to(package_dir.resolve())
            except ValueError as exc:
                raise PlanError(f"path escapes package root: {rel}") from exc
            declared.add(rel)
        else:
            raise PlanError(f"declared source is missing: {rel}")
    actual = {
        p.relative_to(package_dir).as_posix()
        for p in package_dir.rglob("*")
        if p.is_file()
    }
    undeclared = sorted(actual - declared)
    if undeclared:
        raise PlanError("undeclared file(s) in package directory: " + ", ".join(undeclared))
    return sorted(declared)


def recipe_digest(package_dir: str | os.PathLike[str]) -> str:
    """Return the deterministic export archive digest of a package recipe."""
    package_dir = Path(package_dir).resolve()
    if not package_dir.is_dir():
        raise PlanError(f"package directory not found: {package_dir}")
    recipe = _validate_recipe(package_dir, _read_json(package_dir / "recipe.json", "recipe.json"))
    files = _collect_recipe_files(package_dir, recipe)
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w", format=tarfile.USTAR_FORMAT) as tar:
        for rel in files:
            data = (package_dir / rel).read_bytes()
            info = tarfile.TarInfo(name=rel)
            info.size = len(data)
            info.mtime = 0
            info.mode = 0o644
            info.uid = 0
            info.gid = 0
            info.uname = ""
            info.gname = ""
            tar.addfile(info, io.BytesIO(data))
    return _sha256_bytes(buf.getvalue())


def source_digest(package_dir: str | os.PathLike[str]) -> str:
    """Return the upstream source identity digest declared by source.json."""
    package_dir = Path(package_dir).resolve()
    data = _read_json(package_dir / "source.json", "source.json")
    recipe = _read_json(package_dir / "recipe.json", "recipe.json")
    if not isinstance(recipe, dict):
        raise PlanError("recipe.json must be an object")
    _validate_source_json(package_dir, recipe)
    src = data.get("source")
    if not isinstance(src, dict):
        raise PlanError("source.json source must be an object")
    return _sha256_bytes(_canonical(src))


def package_workspace_state(packages_dir: str | os.PathLike[str]) -> dict[str, Any]:
    """Record git commit and a content digest of a local recipe workspace."""
    root = Path(packages_dir).resolve()
    if not root.is_dir():
        raise PlanError(f"packages directory not found: {root}")
    commit = None
    dirty = None
    try:
        top = subprocess.run(
            ["git", "-C", str(root), "rev-parse", "--show-toplevel"],
            capture_output=True,
            text=True,
            timeout=10,
        )
        if top.returncode == 0 and Path(top.stdout.strip()).resolve() == root:
            proc = subprocess.run(
                ["git", "-C", str(root), "rev-parse", "HEAD"],
                capture_output=True,
                text=True,
                timeout=10,
            )
            if proc.returncode == 0:
                commit = proc.stdout.strip()
            status = subprocess.run(
                ["git", "-C", str(root), "status", "--porcelain", "--", "."],
                capture_output=True,
                text=True,
                timeout=10,
            )
            if status.returncode == 0:
                dirty = bool(status.stdout.strip())
    except (OSError, subprocess.SubprocessError):
        pass
    skip_dirs = {".git", "__pycache__", "build", ".pytest_cache"}
    h = hashlib.sha256()
    base = root / "packages" if (root / "packages").is_dir() else root
    for path in sorted(base.rglob("*")):
        if not path.is_file():
            continue
        rel = path.relative_to(root).as_posix()
        if any(part in skip_dirs for part in Path(rel).parts):
            continue
        h.update(rel.encode("utf-8"))
        h.update(b"\0")
        h.update(_sha256_file(path).encode("ascii"))
        h.update(b"\n")
    return {
        "packages_dir": str(root),
        "commit": commit,
        "dirty": dirty,
        "worktree_digest": h.hexdigest(),
    }


# ── Lock validation ────────────────────────────────────────────────────────

def _validate_target_entry(target_name: str, entry: Any) -> None:
    if not isinstance(entry, dict):
        raise LockError(f"target {target_name}: entry must be an object")
    channel = entry.get("channel")
    if channel not in ALLOWED_CHANNELS:
        raise LockError(f"target {target_name}: invalid channel {channel!r}")
    snapshot = entry.get("snapshot")
    if not isinstance(snapshot, str) or not snapshot.strip():
        raise LockError(f"target {target_name}: snapshot must be a non-empty string")
    if channel == "local":
        if not snapshot.startswith("local-"):
            raise LockError(f"target {target_name}: local snapshot must start with 'local-' ({snapshot!r})")
    elif snapshot.lower().startswith("local"):
        raise LockError(
            f"target {target_name}: official channel {channel!r} must not reference local snapshot {snapshot!r}"
        )
    validate_commit(entry.get("recipes_commit"), f"target {target_name}.recipes_commit")
    validate_digest(entry.get("sdk_sha256"), f"target {target_name}.sdk_sha256")
    for key in ("target", "abi", "platform", "arch"):
        if not isinstance(entry.get(key), str) or not entry[key].strip():
            raise LockError(f"target {target_name}: {key} must be a non-empty string")
    if "variant" in entry and (not isinstance(entry["variant"], str) or not entry["variant"]):
        raise LockError(f"target {target_name}: variant must be a non-empty string")
    if "mode" in entry and (not isinstance(entry["mode"], str) or not entry["mode"]):
        raise LockError(f"target {target_name}: mode must be a non-empty string")

    packages = entry.get("packages")
    if not isinstance(packages, dict):
        raise LockError(f"target {target_name}: packages must be an object")
    seen_outputs: set[str] = set()
    for pkg_name, pkg in packages.items():
        if not isinstance(pkg_name, str) or not pkg_name:
            raise LockError(f"target {target_name}: invalid package name {pkg_name!r}")
        if not isinstance(pkg, dict):
            raise LockError(f"target {target_name}: package {pkg_name} must be an object")
        if not isinstance(pkg.get("version"), str) or not pkg["version"].strip():
            raise LockError(f"target {target_name}: package {pkg_name} missing version")
        revision = pkg.get("revision")
        if not isinstance(revision, int) or isinstance(revision, bool) or revision <= 0:
            raise LockError(f"target {target_name}: package {pkg_name} revision must be positive integer")
        source = pkg.get("source")
        if source not in ALLOWED_SOURCES:
            raise LockError(f"target {target_name}: package {pkg_name} has invalid source {source!r}")
        validate_digest(pkg.get("recipe_digest"), f"target {target_name}.package {pkg_name}.recipe_digest")
        validate_digest(pkg.get("source_digest"), f"target {target_name}.package {pkg_name}.source_digest")
        if "recipe_path" in pkg:
            _validate_rel_path(pkg["recipe_path"], f"package {pkg_name}.recipe_path")
        if "publish" in pkg and not isinstance(pkg["publish"], bool):
            raise LockError(f"target {target_name}: package {pkg_name} publish must be a boolean")
        outputs = pkg.get("outputs")
        if not isinstance(outputs, dict) or not outputs:
            raise LockError(f"target {target_name}: package {pkg_name} must declare outputs")
        for out_name, out in outputs.items():
            if not isinstance(out_name, str) or not out_name:
                raise LockError(f"target {target_name}: package {pkg_name} invalid output name {out_name!r}")
            if out_name in seen_outputs:
                raise LockError(f"target {target_name}: duplicate output name {out_name!r}")
            seen_outputs.add(out_name)
            if not isinstance(out, dict):
                raise LockError(f"target {target_name}: output {out_name} must be an object")
            domain = out.get("domain", "target")
            if domain not in OUTPUT_DOMAINS:
                raise LockError(f"target {target_name}: output {out_name} has invalid domain {domain!r}")
            validate_digest(out.get("digest"), f"target {target_name}.output {out_name}.digest")
            size = out.get("size")
            if not isinstance(size, int) or isinstance(size, bool) or size < 0:
                raise LockError(f"target {target_name}: output {out_name} size must be non-negative integer")
            validate_digest(out.get("fingerprint"), f"target {target_name}.output {out_name}.fingerprint")
            for edge_key in ("build_edges", "runtime_edges"):
                edges = out.get(edge_key)
                if not isinstance(edges, list) or any(not isinstance(e, str) or not e for e in edges):
                    raise LockError(f"target {target_name}: output {out_name} {edge_key} must be a list of names")
                if len(set(edges)) != len(edges):
                    raise LockError(f"target {target_name}: output {out_name} {edge_key} has duplicate entries")
            inputs = out.get("build_inputs")
            if inputs is not None:
                if not isinstance(inputs, list):
                    raise LockError(f"target {target_name}: output {out_name} build_inputs must be a list")
                for inp in inputs:
                    if not isinstance(inp, dict) or not isinstance(inp.get("name"), str):
                        raise LockError(f"target {target_name}: output {out_name} invalid build_inputs entry")
                    validate_digest(inp.get("digest"), f"output {out_name}.build_inputs.digest")
                    validate_digest(inp.get("fingerprint"), f"output {out_name}.build_inputs.fingerprint")


def is_version_lock(lock: Any) -> bool:
    return isinstance(lock, dict) and lock.get("format") == 3


def _validate_v3_lock(lock: dict[str, Any]) -> dict[str, Any]:
    packages = lock.get("packages")
    if not isinstance(packages, dict) or not packages:
        raise LockError("format 3 lock must declare a non-empty 'packages' object")
    seen_outputs: set[str] = set()
    for pkg_name, pkg in packages.items():
        if not isinstance(pkg_name, str) or not pkg_name:
            raise LockError(f"invalid package name {pkg_name!r}")
        if not isinstance(pkg, dict):
            raise LockError(f"package {pkg_name} must be an object")
        ver = pkg.get("version")
        if not isinstance(ver, str) or not ver.strip() or "/" in ver or ".." in ver:
            raise LockError(f"package {pkg_name}: version must be a valid non-empty string")
        if "publish" in pkg and not isinstance(pkg["publish"], bool):
            raise LockError(f"package {pkg_name}: publish must be a boolean")
        if "recipe_path" in pkg:
            _validate_rel_path(pkg["recipe_path"], f"package {pkg_name}.recipe_path")
        outputs = pkg.get("outputs")
        if outputs is not None:
            if not isinstance(outputs, dict) or not outputs:
                raise LockError(f"package {pkg_name}: outputs must be a non-empty object")
            for out_name, out in outputs.items():
                if not isinstance(out_name, str) or not out_name:
                    raise LockError(f"package {pkg_name}: invalid output name {out_name!r}")
                if out_name in seen_outputs:
                    raise LockError(f"duplicate output name {out_name!r}")
                seen_outputs.add(out_name)
                if not isinstance(out, dict):
                    raise LockError(f"package {pkg_name}: output {out_name} must be an object")
                domain = out.get("domain", "target")
                if domain not in OUTPUT_DOMAINS:
                    raise LockError(f"package {pkg_name}: output {out_name} has invalid domain {domain!r}")
                for edge_key in ("build_edges", "runtime_edges"):
                    if edge_key in out:
                        edges = out[edge_key]
                        if not isinstance(edges, list) or any(not isinstance(e, str) or not e for e in edges):
                            raise LockError(f"package {pkg_name}: output {out_name} {edge_key} must be a list of names")
                        if len(set(edges)) != len(edges):
                            raise LockError(f"package {pkg_name}: output {out_name} {edge_key} has duplicate entries")
    targets = lock.get("targets")
    if not isinstance(targets, dict) or not targets:
        raise LockError("format 3 lock must declare at least one target")
    for target_name, entry in targets.items():
        if not isinstance(entry, dict):
            raise LockError(f"target {target_name} must be an object")
        channel = entry.get("channel")
        if channel not in ALLOWED_CHANNELS:
            raise LockError(f"target {target_name}: channel {channel!r} must be one of {sorted(ALLOWED_CHANNELS)}")
        for key in ("target", "abi", "platform", "arch"):
            if not isinstance(entry.get(key), str) or not entry[key].strip():
                raise LockError(f"target {target_name}: {key} must be a non-empty string")
        if "variant" in entry and (not isinstance(entry["variant"], str) or not entry["variant"]):
            raise LockError(f"target {target_name}: variant must be a non-empty string")
        if "mode" in entry and (not isinstance(entry["mode"], str) or not entry["mode"]):
            raise LockError(f"target {target_name}: mode must be a non-empty string")
    return lock


def validate_lock(lock: Any) -> dict[str, Any]:
    if not isinstance(lock, dict):
        raise LockError("lock must be a JSON object")
    fmt = lock.get("format")
    if fmt == 3:
        return _validate_v3_lock(lock)
    if fmt != 2:
        raise LockError(f"unsupported lock format {fmt!r}; expected 2 or 3")
    targets = lock.get("targets")
    if not isinstance(targets, dict) or not targets:
        raise LockError("lock must declare at least one target")
    for target_name, entry in targets.items():
        _validate_target_entry(target_name, entry)
    return lock


def load_lock(path: str | os.PathLike[str]) -> dict[str, Any]:
    return validate_lock(_read_json(Path(path), "lock file"))


# ── Fingerprints ───────────────────────────────────────────────────────────

def compute_output_fingerprint(node: dict[str, Any], build_edges: list[dict[str, Any]]) -> str:
    """Hash one output's compile inputs plus its direct build edge identities."""
    payload = {
        "format": 2,
        "package": node["package"],
        "output": node["name"],
        "version": node["version"],
        "revision": node["revision"],
        "source": node["source"],
        "recipe_digest": node["recipe_digest"],
        "source_digest": node["source_digest"],
        "sdk_sha256": node["sdk_sha256"],
        "target": node["target"],
        "abi": node["abi"],
        "platform": node["platform"],
        "variant": node.get("variant", "normal"),
        "mode": node.get("mode", "release"),
        "build_edges": [
            {
                "name": edge["name"],
                "digest": edge.get("digest"),
                "fingerprint": edge.get("fingerprint"),
            }
            for edge in build_edges
        ],
    }
    return _sha256_bytes(_canonical(payload))


def _normalize_overrides(overrides: Any) -> dict[str, Any]:
    if overrides is None:
        return {}
    if isinstance(overrides, (str, os.PathLike)):
        return {"packages_dir": str(overrides)}
    if not isinstance(overrides, dict):
        raise PlanError("overrides must be a mapping or a packages directory path")
    return dict(overrides)


def _snapshot_object_path(snapshot_store: Path | None, digest: str) -> Path | None:
    if snapshot_store is None:
        return None
    root = Path(snapshot_store)
    candidates = [
        root / "objects" / "sha256" / digest,
        root / "sha256" / digest,
        root / digest,
    ]
    for candidate in candidates:
        if candidate.is_file():
            return candidate
    return candidates[0]


def _build_graph(target_entry: dict[str, Any]) -> dict[str, dict[str, Any]]:
    graph: dict[str, dict[str, Any]] = {}
    for pkg_name, pkg in target_entry["packages"].items():
        for out_name, out in pkg["outputs"].items():
            node = {
                "name": out_name,
                "package": pkg_name,
                "version": pkg["version"],
                "revision": pkg["revision"],
                "source": pkg["source"],
                "recipe_digest": pkg["recipe_digest"],
                "source_digest": pkg["source_digest"],
                "recipe_path": pkg.get("recipe_path", f"packages/{pkg_name}"),
                "sdk_sha256": target_entry["sdk_sha256"],
                "target": target_entry["target"],
                "abi": target_entry["abi"],
                "platform": target_entry["platform"],
                "arch": target_entry["arch"],
                "variant": target_entry.get("variant", "normal"),
                "mode": target_entry.get("mode", "release"),
                "digest": out["digest"],
                "size": out["size"],
                "fingerprint": out["fingerprint"],
                "build_edges": list(out["build_edges"]),
                "runtime_edges": list(out["runtime_edges"]),
                "build_inputs": out.get("build_inputs"),
                "domain": out.get("domain", "target"),
            }
            if out_name in graph:
                raise LockError(f"duplicate output name {out_name!r}")
            graph[out_name] = node
    return graph


def output_cache_context(
    target_entry: dict[str, Any], variant: str, mode: str, domain: str = "target"
) -> dict[str, str]:
    if domain == "noarch":
        # Architecture-independent data outputs (e.g. ca-certificates) produce
        # identical bytes across profiles, platforms, variants, and modes.
        return {
            "target": "noarch",
            "abi": "noarch",
            "variant": "noarch",
            "mode": "noarch",
            "platform": "noarch",
        }
    if domain == "host":
        # Host-domain outputs are native to the build machine and identical
        # across target profiles; keep them in a host-only context so one
        # shared cache can serve every target without cross-target reuse.
        return {
            "target": "host",
            "abi": "host",
            "variant": variant,
            "mode": mode,
            "platform": "host",
        }
    return {
        "target": target_entry["target"],
        "abi": target_entry["abi"],
        "variant": variant,
        "mode": mode,
        "platform": target_entry["platform"],
    }


def _cache_context(node: dict[str, Any], variant: str, mode: str) -> dict[str, str]:
    return output_cache_context(node, variant, mode, node.get("domain", "target"))


def _prepare_override_packages(
    packages: dict[str, dict[str, Any]],
    packages_dir: Path | None,
    explicit_packages: dict[str, Path] | None,
    workspace: dict[str, Any] | None,
) -> tuple[dict[str, tuple[str, str]], dict[str, str]]:
    """Return effective (recipe_digest, source_digest) and changed reasons per package."""
    effective: dict[str, tuple[str, str]] = {}
    changed: dict[str, str] = {}
    for pkg_name, pkg in packages.items():
        effective[pkg_name] = (pkg["recipe_digest"], pkg["source_digest"])
        pkg_dir: Path | None = None
        if pkg["source"] == "external":
            if explicit_packages and pkg_name in explicit_packages:
                pkg_dir = Path(explicit_packages[pkg_name])
            elif packages_dir is not None:
                pkg_dir = packages_dir / pkg.get("recipe_path", f"packages/{pkg_name}")
                if not pkg_dir.is_dir():
                    raise PlanError(
                        f"external package {pkg_name!r} missing from PACKAGES_DIR: {pkg_dir}"
                    )
        if pkg_dir is None:
            continue
        rd = recipe_digest(pkg_dir)
        sd = source_digest(pkg_dir)
        effective[pkg_name] = (rd, sd)
        if rd != pkg["recipe_digest"] or sd != pkg["source_digest"]:
            commit = (workspace or {}).get("commit")
            ws_digest = (workspace or {}).get("worktree_digest")
            detail = f"local recipe override changed: {pkg_name}"
            if commit or ws_digest:
                detail += f" (commit={commit or 'none'}, workspace={ws_digest or 'unknown'})"
            changed[pkg_name] = detail
    return effective, changed


def _fingerprint_graph(
    graph: dict[str, dict[str, Any]],
    effective_pkg: dict[str, tuple[str, str]],
    target_entry: dict[str, Any],
    sdk_sha256: str,
    variant: str,
    mode: str,
) -> tuple[dict[str, str], dict[str, str]]:
    """Compute current fingerprints and initial dirty reasons for every output."""
    current: dict[str, str] = {}
    dirty: dict[str, str] = {}
    visiting: set[str] = set()

    def visit(name: str) -> str:
        if name in current:
            return current[name]
        if name in visiting:
            raise LockError(f"dependency cycle detected at {name!r}")
        visiting.add(name)
        node = graph[name]
        recipe, source = effective_pkg[node["package"]]
        edge_specs: list[dict[str, Any]] = []
        missing_edges: list[str] = []
        for edge in node["build_edges"]:
            if edge not in graph:
                missing_edges.append(edge)
                edge_specs.append({"name": edge, "digest": None, "fingerprint": None})
                continue
            child_fp = visit(edge)
            edge_specs.append(
                {
                    "name": edge,
                    "digest": graph[edge]["digest"],
                    "fingerprint": child_fp,
                }
            )
        meta = dict(node)
        meta["recipe_digest"] = recipe
        meta["source_digest"] = source
        meta["sdk_sha256"] = sdk_sha256
        meta["variant"] = variant
        meta["mode"] = mode
        fp = compute_output_fingerprint(meta, edge_specs)
        current[name] = fp
        visiting.remove(name)

        reasons: list[str] = []
        if missing_edges:
            reasons.append("build edge missing from lock: " + ", ".join(missing_edges))
        # Detect a local override through differing effective package digests.
        pkg = target_entry["packages"][node["package"]]
        if (recipe, source) != (pkg["recipe_digest"], pkg["source_digest"]):
            reasons.append(f"local recipe override changed: {node['package']}")
        if sdk_sha256 != target_entry["sdk_sha256"]:
            reasons.append("SDK digest changed")
        if fp != node["fingerprint"]:
            stored_inputs = node.get("build_inputs")
            if isinstance(stored_inputs, list):
                stored_by_name = {item["name"]: item for item in stored_inputs}
                for spec in edge_specs:
                    old = stored_by_name.get(spec["name"])
                    if old is None:
                        continue
                    if old["digest"] != spec.get("digest"):
                        reasons.append(f"build input digest changed: {spec['name']}")
                    elif old["fingerprint"] != spec.get("fingerprint"):
                        reasons.append(f"build input fingerprint changed: {spec['name']}")
            if not reasons:
                reasons.append("locked input fingerprint mismatch")
        if reasons:
            dirty[name] = "; ".join(dict.fromkeys(reasons))
        return fp

    for name in sorted(graph):
        visit(name)
    return current, dirty


def _select_nodes(
    graph: dict[str, dict[str, Any]],
    roots: list[str],
    dirty: dict[str, str],
    target_name: str,
    *,
    follow_runtime: bool = True,
) -> tuple[set[str], set[str]]:
    selected: set[str] = set()
    runtime_flag: set[str] = set()
    expanded_runtime: set[str] = set()
    expanded_build: set[str] = set()
    work: list[tuple[str, str]] = []
    for root in roots:
        if root not in graph:
            raise PlanError(f"root output {root!r} is not in lock target {target_name!r}")
        work.append((root, "runtime"))
    while work:
        name, kind = work.pop(0)
        if name not in graph:
            raise PlanError(f"dependency {name!r} is not in lock target {target_name!r}")
        if kind == "runtime" and follow_runtime:
            runtime_flag.add(name)
        newly_selected = name not in selected
        if newly_selected:
            selected.add(name)
        if follow_runtime and name in runtime_flag and name not in expanded_runtime:
            expanded_runtime.add(name)
            for edge in graph[name]["runtime_edges"]:
                if edge not in graph:
                    raise LockError(f"output {name!r} runtime edge {edge!r} is missing from lock")
                work.append((edge, "runtime"))
        if name in dirty and name not in expanded_build:
            expanded_build.add(name)
            for edge in graph[name]["build_edges"]:
                if edge in graph:
                    work.append((edge, "build"))
    return selected, runtime_flag


def _topological_order(
    graph: dict[str, dict[str, Any]],
    selected: set[str],
    runtime_flag: set[str],
    dirty: dict[str, str],
    roots: list[str],
) -> tuple[list[str], dict[str, list[str]]]:
    deps: dict[str, list[str]] = {}
    for name in selected:
        node = graph[name]
        items: list[str] = []
        if name in runtime_flag:
            for edge in node["runtime_edges"]:
                if edge in selected:
                    items.append(edge)
        if name in dirty:
            for edge in node["build_edges"]:
                if edge in selected:
                    items.append(edge)
        deps[name] = list(dict.fromkeys(items))
    state: dict[str, int] = {}
    order: list[str] = []

    def visit(name: str) -> None:
        mark = state.get(name, 0)
        if mark == 1:
            raise LockError(f"selected dependency cycle detected at {name!r}")
        if mark == 2:
            return
        state[name] = 1
        for dep in deps[name]:
            visit(dep)
        state[name] = 2
        order.append(name)

    for root in roots:
        if root in selected:
            visit(root)
    for name in sorted(selected):
        visit(name)
    return order, deps


def _build_chains(
    deps: dict[str, list[str]], roots: list[str], selected: set[str]
) -> dict[str, list[str]]:
    chains: dict[str, list[str]] = {}
    queue: list[str] = []
    for root in roots:
        if root in selected and root not in chains:
            chains[root] = [root]
            queue.append(root)
    while queue:
        name = queue.pop(0)
        for dep in deps.get(name, []):
            if dep not in chains:
                chains[dep] = chains[name] + [dep]
                queue.append(dep)
    for name in sorted(selected):
        chains.setdefault(name, [name])
    return chains


def _resolve_extra_roots(extra_pkgs: Iterable[str], target_entry: dict[str, Any]) -> list[str]:
    packages = target_entry["packages"]
    graph_names = {
        out_name: pkg_name
        for pkg_name, pkg in packages.items()
        for out_name in pkg["outputs"]
    }
    result: list[str] = []
    for raw in extra_pkgs:
        for item in str(raw).replace(",", " ").split():
            if item in graph_names:
                result.append(item)
            elif item in packages:
                pkg = packages[item]
                if item in pkg["outputs"]:
                    result.append(item)
                elif len(pkg["outputs"]) == 1:
                    result.append(next(iter(pkg["outputs"])))
                else:
                    raise PlanError(
                        f"extra package {item!r} has multiple outputs and none named {item!r}"
                    )
            else:
                raise PlanError(f"extra package {item!r} is not in the lock target")
    return result


def _prepare_command(name: str, digest: str, snapshot: str, cache_root: str) -> str:
    return (
        f"fetch sha256:{digest} ({name}) from snapshot {snapshot} and store it in {cache_root}"
    )


def resolve(
    roots: Iterable[str],
    target: str,
    lock: dict[str, Any],
    overrides: Any = None,
) -> list[dict[str, Any]]:
    """Resolve selected roots against a lock target without downloading anything.

    roots: iterable of output names (or package names with a matching output)
    target: target key in lock["targets"], e.g. "x86_64-clang"
    lock: the complete lock object (format 2)
    overrides: optional mapping with keys:
      packages_dir, packages, cache, offline, snapshot_store,
      variant, mode, sdk_sha256, prepare_prefix, follow_runtime
    """
    validate_lock(lock)
    if is_version_lock(lock):
        from tools.pkg.version_index import expand_v3_lock_offline
        lock = expand_v3_lock_offline(lock)
    if target not in lock["targets"]:
        raise LockError(f"lock has no target {target!r}")
    target_entry = lock["targets"][target]
    opts = _normalize_overrides(overrides)

    root_list = [str(r) for r in roots]
    if not root_list:
        return []
    graph = _build_graph(target_entry)
    # Accept package names when they unambiguously identify an output.
    normalized_roots: list[str] = []
    for root in root_list:
        if root in graph:
            normalized_roots.append(root)
        elif root in target_entry["packages"]:
            pkg = target_entry["packages"][root]
            if root in pkg["outputs"]:
                normalized_roots.append(root)
            elif len(pkg["outputs"]) == 1:
                normalized_roots.append(next(iter(pkg["outputs"])))
            else:
                raise PlanError(
                    f"root package {root!r} has multiple outputs and none named {root!r}"
                )
        else:
            raise PlanError(f"root output {root!r} is not in lock target {target!r}")
    root_list = normalized_roots

    packages_dir = opts.get("packages_dir")
    packages_dir = Path(packages_dir).resolve() if packages_dir else None
    workspace = package_workspace_state(packages_dir) if packages_dir else None
    explicit_packages = None
    if opts.get("packages"):
        if not isinstance(opts["packages"], dict):
            raise PlanError("overrides.packages must be a mapping of package name to recipe dir")
        explicit_packages = {str(k): Path(v) for k, v in opts["packages"].items()}

    effective_pkg, override_changed = _prepare_override_packages(
        target_entry["packages"], packages_dir, explicit_packages, workspace
    )
    sdk_sha256 = opts.get("sdk_sha256") or target_entry["sdk_sha256"]
    validate_digest(sdk_sha256, "overrides.sdk_sha256")
    variant = opts.get("variant") or target_entry.get("variant", "normal")
    mode = opts.get("mode") or target_entry.get("mode", "release")
    offline = bool(opts.get("offline", False))
    follow_runtime = bool(opts.get("follow_runtime", True))
    cache_arg = opts.get("cache")
    cache = cache_arg if isinstance(cache_arg, Cache) else Cache(cache_arg)
    snapshot_store = opts.get("snapshot_store")
    snapshot_store = Path(snapshot_store).resolve() if snapshot_store else None
    snapshot_id = target_entry["snapshot"]

    current_fp, dirty = _fingerprint_graph(
        graph, effective_pkg, target_entry, sdk_sha256, variant, mode
    )
    # Refine override reasons with workspace coordinates.
    for pkg_name, reason in override_changed.items():
        for name, node in graph.items():
            if node["package"] == pkg_name and name in dirty:
                dirty[name] = reason

    # Cache/snapshot availability can turn an online miss into a rebuild.
    cache_hits: dict[str, bool] = {}
    snapshot_have: dict[str, bool] = {}
    loop_guard = 0
    while True:
        loop_guard += 1
        if loop_guard > len(graph) + 4:
            raise PlanError("resolution did not converge")
        selected, runtime_flag = _select_nodes(
            graph, root_list, dirty, target, follow_runtime=follow_runtime
        )
        added_dirty = False
        for name in sorted(selected):
            if name in dirty:
                continue
            node = graph[name]
            if name not in cache_hits:
                context = _cache_context(node, variant, mode)
                try:
                    data = cache.get(node["digest"], context)
                except CacheError:
                    raise
                cache_hits[name] = data is not None
            if cache_hits[name]:
                continue
            if offline:
                continue
            if snapshot_store is not None:
                if name not in snapshot_have:
                    path = _snapshot_object_path(snapshot_store, node["digest"])
                    if path is not None and path.is_file():
                        actual = _sha256_file(path)
                        if actual != node["digest"]:
                            raise DigestError(
                                f"snapshot object digest mismatch for {name}: expected {node['digest']}, got {actual}"
                            )
                        snapshot_have[name] = True
                    else:
                        snapshot_have[name] = False
                if not snapshot_have[name]:
                    dirty[name] = (
                        f"locked object absent from cache and snapshot {snapshot_id}; rebuild from locked source"
                    )
                    added_dirty = True
        if not added_dirty:
            break
        changed = True
        while changed:
            changed = False
            for name, node in graph.items():
                if name in dirty:
                    continue
                for edge in node["build_edges"]:
                    if edge in dirty:
                        dirty[name] = f"build input changed: {edge}"
                        changed = True
                        break
        # prune stale cache availability for newly dirty nodes
        for name in list(cache_hits):
            if name in dirty:
                cache_hits.pop(name, None)

    selected, runtime_flag = _select_nodes(
        graph, root_list, dirty, target, follow_runtime=follow_runtime
    )
    order, deps = _topological_order(graph, selected, runtime_flag, dirty, root_list)
    chains = _build_chains(deps, root_list, selected)

    plan: list[dict[str, Any]] = []
    missing: list[dict[str, Any]] = []
    for name in order:
        node = graph[name]
        context = _cache_context(node, variant, mode)
        action: str
        reason: str
        if name in dirty:
            action = "build"
            reason = dirty[name]
        else:
            hit = cache_hits.get(name)
            if hit is None:
                try:
                    data = cache.get(node["digest"], context)
                except CacheError:
                    raise
                hit = data is not None
                cache_hits[name] = hit
            if hit:
                action = "hit"
                reason = (
                    "cache hit (context "
                    + ", ".join(f"{k}={context[k]}" for k in CONTEXT_KEYS if k in context)
                    + ")"
                )
            elif offline:
                action = "missing"
                reason = f"offline and not in cache ({cache.root})"
            else:
                have = snapshot_have.get(name)
                if snapshot_store is not None and have is None:
                    path = _snapshot_object_path(snapshot_store, node["digest"])
                    if path is not None and path.is_file():
                        actual = _sha256_file(path)
                        if actual != node["digest"]:
                            raise DigestError(
                                f"snapshot object digest mismatch for {name}: expected {node['digest']}, got {actual}"
                            )
                        have = True
                        snapshot_have[name] = True
                    else:
                        have = False
                        snapshot_have[name] = False
                if snapshot_store is not None and not have:
                    action = "build"
                    reason = (
                        f"locked object absent from cache and snapshot {snapshot_id}; rebuild from locked source"
                    )
                else:
                    action = "fetch"
                    reason = f"fetch locked object from snapshot {snapshot_id} (explain does not download)"
        item = {
            "name": name,
            "action": action,
            "reason": reason,
            "digest": node["digest"],
            "package": node["package"],
            "version": node["version"],
            "revision": node["revision"],
            "source": node["source"],
            "size": node["size"],
            "chain": chains.get(name, [name]),
            "fingerprint": current_fp[name],
            "context": {k: context[k] for k in CONTEXT_KEYS if k in context},
        }
        if action == "missing":
            item["prepare"] = _prepare_command(name, node["digest"], snapshot_id, str(cache.root))
            missing.append(item)
        plan.append(item)

    if missing:
        raise OfflineMissingError(missing, plan=plan, cache_root=str(cache.root))
    return plan


# ── CLI ────────────────────────────────────────────────────────────────────

def load_image_set(name: str, set_dir: str | os.PathLike[str]) -> dict[str, Any]:
    path = Path(set_dir) / f"{name}.json"
    data = _read_json(path, "image set")
    if not isinstance(data, dict):
        raise PlanError(f"image set {path} must be an object")
    roots = data.get("roots")
    if not isinstance(roots, list) or not roots or any(not isinstance(r, str) or not r for r in roots):
        raise PlanError(f"image set {name!r} must declare a non-empty roots list")
    if len(set(roots)) != len(roots):
        raise PlanError(f"image set {name!r} has duplicate roots")
    return data


def _format_explain(
    plan: list[dict[str, Any]],
    *,
    goal: str,
    image_set: str,
    target: str,
    target_entry: dict[str, Any],
    lock_path: str,
    roots: list[str],
    workspace: dict[str, Any] | None,
    offline: bool,
) -> str:
    lines = [
        f"pkg-explain: goal={goal} image_set={image_set} target={target} "
        f"snapshot={target_entry['snapshot']} channel={target_entry['channel']}",
        f"lock: {lock_path} recipes_commit={target_entry['recipes_commit']} "
        f"sdk_sha256={target_entry['sdk_sha256']}",
        f"target: {target_entry['target']} abi={target_entry['abi']} "
        f"platform={target_entry['platform']} arch={target_entry['arch']} "
        f"variant={target_entry.get('variant', 'normal')} mode={target_entry.get('mode', 'release')} "
        f"offline={str(offline).lower()}",
        "roots: " + ", ".join(roots),
    ]
    if workspace:
        lines.append(
            "workspace override: commit={commit} dirty={dirty} worktree_digest={digest} path={path}".format(
                commit=workspace.get("commit"),
                dirty=workspace.get("dirty"),
                digest=workspace.get("worktree_digest"),
                path=workspace.get("packages_dir"),
            )
        )
    lines.append("plan (dependency-first):")
    for item in plan:
        chain = " -> ".join(item["chain"])
        context = item.get("context") or {}
        lines.append(
            f"  [{item['action']}] {item['name']} {item['version']} rev {item['revision']} "
            f"sha256:{item['digest']} size={item['size']} bytes"
        )
        lines.append(f"      source: {item['source']}")
        lines.append(f"      chain: {chain}")
        lines.append(f"      reason: {item['reason']}")
        if context:
            lines.append(
                "      context: "
                + " ".join(f"{k}={context[k]}" for k in CONTEXT_KEYS if k in context)
            )
    total = sum(item["size"] for item in plan if item["action"] in ("hit", "fetch", "build"))
    lines.append(f"estimated payload bytes: {total}")
    lines.append("note: no downloads or builds were performed")
    return "\n".join(lines)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--explain", action="store_true", help="print the resolved plan")
    parser.add_argument("--profile", default=os.environ.get("PROFILE", "x86_64-clang"))
    parser.add_argument("--lock", type=Path, default=ROOT / "config" / "packages.lock")
    parser.add_argument("--set-dir", type=Path, default=ROOT / "config" / "image-sets")
    parser.add_argument("--set", dest="image_set", default="base")
    parser.add_argument("--goal", default="image")
    parser.add_argument("--extra-pkgs", default="")
    parser.add_argument("--packages-dir", type=Path, default=None)
    parser.add_argument("--cache", type=Path, default=None)
    parser.add_argument("--snapshot-store", type=Path, default=None)
    parser.add_argument("--offline", action="store_true")
    parser.add_argument("--variant", default=None)
    parser.add_argument("--mode", default=None)
    parser.add_argument("--sdk-sha256", default=None)
    parser.add_argument("--json", action="store_true", help="emit JSON plan")
    args = parser.parse_args(argv)

    try:
        lock = load_lock(args.lock)
        if is_version_lock(lock):
            from tools.pkg.version_index import expand_v3_lock_offline
            lock = expand_v3_lock_offline(lock)
        if args.profile not in lock["targets"]:
            raise LockError(f"lock {args.lock} has no target {args.profile!r}")
        target_entry = lock["targets"][args.profile]
        image_set = load_image_set(args.image_set, args.set_dir)
        roots = list(image_set["roots"])
        extra = _resolve_extra_roots([args.extra_pkgs], target_entry)
        for item in extra:
            if item not in roots:
                roots.append(item)
        overrides: dict[str, Any] = {"offline": args.offline}
        if args.packages_dir is not None:
            overrides["packages_dir"] = args.packages_dir
        if args.cache is not None:
            overrides["cache"] = args.cache
        if args.snapshot_store is not None:
            overrides["snapshot_store"] = args.snapshot_store
        if args.variant:
            overrides["variant"] = args.variant
        if args.mode:
            overrides["mode"] = args.mode
        if args.sdk_sha256:
            overrides["sdk_sha256"] = args.sdk_sha256
        plan = resolve(roots, args.profile, lock, overrides)
        workspace = (
            package_workspace_state(args.packages_dir.resolve()) if args.packages_dir else None
        )
        if args.json:
            print(
                json.dumps(
                    {
                        "goal": args.goal,
                        "image_set": args.image_set,
                        "target": args.profile,
                        "snapshot": target_entry["snapshot"],
                        "roots": roots,
                        "workspace": workspace,
                        "plan": plan,
                    },
                    indent=2,
                    sort_keys=True,
                )
            )
        else:
            print(
                _format_explain(
                    plan,
                    goal=args.goal,
                    image_set=args.image_set,
                    target=args.profile,
                    target_entry=target_entry,
                    lock_path=str(args.lock),
                    roots=roots,
                    workspace=workspace,
                    offline=args.offline,
                )
            )
        return 0
    except OfflineMissingError as exc:
        print(f"pkg-explain: ERROR: {exc}", file=sys.stderr)
        return 3
    except (PlanError, CacheError) as exc:
        print(f"pkg-explain: ERROR: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
