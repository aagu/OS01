#!/usr/bin/env python3
"""ospkg v2 central repository release pipeline.

The store is a static, immutable-content tree::

    objects/sha256/<digest>
    identities/<identity-hash>.json
    snapshots/<id>/release.json + release.sig
    snapshots/<id>/<arch>/<platform>/<abi>/INDEX.v2
    channels/<channel>/<arch>/<platform>/<abi>/current
    leases/*.json

Publishing validates local v2 snapshots produced by scripts/mk_pkg_repo.py,
merges them with external candidate manifests, checks package content and
licensing, uploads immutable objects, writes an immutable signed snapshot and
finally conditionally replaces signed channel pointers.
"""

from __future__ import annotations

import argparse
import contextlib
import fcntl
import hashlib
import json
import os
import re
import shutil
import sys
import tempfile
from datetime import datetime, timedelta, timezone
from pathlib import Path
from typing import Any, Callable

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.pkg import _common, plan as plan_mod  # noqa: E402
from tools.pkg import signing, v2  # noqa: E402
from tools.pkg._common import (  # noqa: E402
    atomic_write as _atomic_write,
    fsync_dir as _fsync_dir,
    sha256_bytes as _sha256_bytes,
    sha256_file as _sha256_file,
)


class ReleaseError(RuntimeError):
    pass


class VerifyError(ReleaseError):
    pass


class SequenceError(ReleaseError):
    pass


class SnapshotError(ReleaseError):
    pass


class PolicyError(ReleaseError):
    pass


class MissingPackageError(ReleaseError):
    pass


class UnauthorizedContentError(ReleaseError):
    pass


IDENTITY_FIELDS = ("domain", "name", "version", "revision", "arch", "platform", "abi")
RELEASE_TOP_KEYS = {"format", "channel", "snapshot", "sequence", "created_at", "targets"}
TARGET_ENTRY_KEYS = {
    "profile", "target", "arch", "platform", "abi",
    "recipes_commit", "sdk_sha256", "index", "index_sha256",
}
SHA_RE = re.compile(r"^[0-9a-f]{64}$")
COMMIT_RE = re.compile(r"^[0-9a-f]{40}$")
CHANNEL_RE = re.compile(r"^[a-z0-9][a-z0-9_-]{0,31}$")
TARGET_RE = re.compile(r"^[a-z0-9][a-z0-9_.-]{0,63}$")


# ── generic helpers ─────────────────────────────────────────────────────────

def _read_json_file(path: Path, what: str, err: type[Exception] = ReleaseError) -> Any:
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        raise err(f"cannot read {what} {path}: {exc}") from exc


def _parse_iso_datetime(value: Any, what: str, err: type[Exception] = ReleaseError) -> datetime:
    if not isinstance(value, str) or not value.strip():
        raise err(f"{what}: timestamp must be a non-empty string")
    text = value.strip()
    if text.endswith("Z") or text.endswith("z"):
        text = text[:-1] + "+00:00"
    try:
        parsed = datetime.fromisoformat(text)
    except ValueError as exc:
        raise err(f"{what}: invalid timestamp {value!r}") from exc
    if parsed.tzinfo is None:
        parsed = parsed.replace(tzinfo=timezone.utc)
    return parsed.astimezone(timezone.utc)


def _utc_now() -> str:
    return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


@contextlib.contextmanager
def _store_lock(store: Path):
    lock_dir = store / ".locks"
    lock_dir.mkdir(parents=True, exist_ok=True)
    lock_path = lock_dir / "store.lock"
    with lock_path.open("a+b") as handle:
        fcntl.flock(handle.fileno(), fcntl.LOCK_EX)
        try:
            yield
        finally:
            fcntl.flock(handle.fileno(), fcntl.LOCK_UN)


def _validate_policy(policy: Any) -> dict[str, Any]:
    if not isinstance(policy, dict):
        raise PolicyError("release policy must be an object")
    if policy.get("format") != 1:
        raise PolicyError("release policy format must be 1")
    allowed = policy.get("allowed_licenses")
    if not isinstance(allowed, list) or not allowed or any(
        not isinstance(item, str) or not item.strip() for item in allowed
    ):
        raise PolicyError("release policy allowed_licenses must be a non-empty list of names")
    support_days = policy.get("support_days")
    if not isinstance(support_days, int) or isinstance(support_days, bool) or support_days < 0:
        raise PolicyError("release policy support_days must be a non-negative integer")
    store_cfg = policy.get("store")
    if not isinstance(store_cfg, dict):
        raise PolicyError("release policy store must be an object")
    for key in ("kind", "url"):
        if not isinstance(store_cfg.get(key), str) or not store_cfg[key].strip():
            raise PolicyError(f"release policy store.{key} must be a non-empty string")
    return policy


def _validate_trust(trust_keys: Any) -> list[dict[str, str]]:
    if not isinstance(trust_keys, list) or not trust_keys:
        raise PolicyError("trust root must contain at least one key")
    try:
        return signing.validate_trust({"format": 1, "keys": trust_keys})
    except signing.SigningError as exc:
        raise PolicyError(f"invalid trust root: {exc}") from exc


def _validate_key(key: Any, channel: str, trust: list[dict[str, str]]) -> dict[str, Any]:
    if channel not in signing.CHANNELS:
        raise PolicyError(f"official channel must be testing or stable, got {channel!r}")
    if not isinstance(key, dict):
        raise PolicyError("signing key must be an object")
    alg = key.get("alg", signing.ALG)
    if alg != signing.ALG:
        raise PolicyError(f"signing key has unsupported algorithm {alg!r}")
    try:
        rebuilt = signing.private_key_from_scalar(
            str(key.get("key_id", "")), str(key.get("channel", "")), str(key.get("d", ""))
        )
    except signing.SigningError as exc:
        raise PolicyError(f"invalid signing key: {exc}") from exc
    if key.get("public_key") not in (None, rebuilt["public_key"]):
        raise PolicyError("signing key public_key does not match private scalar")
    if rebuilt["channel"] != channel:
        raise PolicyError(
            f"signing key {rebuilt['key_id']!r} is authorized for {rebuilt['channel']!r}, not {channel!r}"
        )
    trusted = next((entry for entry in trust if entry["key_id"] == rebuilt["key_id"]), None)
    if trusted is None:
        raise PolicyError(f"signing key {rebuilt['key_id']!r} is not present in the trust root")
    if trusted["channel"] != rebuilt["channel"] or trusted["public_key"] != rebuilt["public_key"]:
        raise PolicyError(f"signing key {rebuilt['key_id']!r} does not match the trust root")
    return rebuilt


def _validate_snapshot_id(snapshot: Any, *, official: bool = True) -> str:
    if not isinstance(snapshot, str) or not signing.SNAPSHOT_RE.fullmatch(snapshot):
        raise SnapshotError(f"invalid snapshot id {snapshot!r}")
    if official and snapshot.lower().startswith("local"):
        raise SnapshotError(f"official snapshot must not start with 'local': {snapshot!r}")
    return snapshot


# ── release / index schema ─────────────────────────────────────────────────

def _serialize_release_doc(doc: dict[str, Any]) -> bytes:
    return (
        json.dumps(doc, sort_keys=True, separators=(",", ":"), ensure_ascii=False) + "\n"
    ).encode("utf-8")


def _parse_release_doc(data: bytes, err: type[Exception] = VerifyError) -> dict[str, Any]:
    if not isinstance(data, (bytes, bytearray)) or not data:
        raise err("release.json is empty")
    if b"\x00" in data or b"\r" in data:
        raise err("release.json must be LF-only and contain no NUL")
    try:
        doc = json.loads(bytes(data).decode("utf-8"))
    except (UnicodeDecodeError, ValueError) as exc:
        raise err(f"release.json is not valid JSON: {exc}") from exc
    if not isinstance(doc, dict):
        raise err("release.json must be an object")
    if set(doc) != RELEASE_TOP_KEYS:
        raise err(f"release.json fields must be {sorted(RELEASE_TOP_KEYS)}")
    fmt = doc.get("format")
    if fmt != 2 or isinstance(fmt, bool):
        raise err("release.json format must be 2")
    if doc.get("channel") != "snapshot":
        raise err("release.json channel must be 'snapshot'")
    snapshot = doc.get("snapshot")
    if not isinstance(snapshot, str) or not signing.SNAPSHOT_RE.fullmatch(snapshot):
        raise err(f"release.json invalid snapshot id {snapshot!r}")
    if snapshot.lower().startswith("local"):
        raise err(f"release.json official snapshot must not start with 'local': {snapshot!r}")
    sequence = doc.get("sequence")
    if not isinstance(sequence, int) or isinstance(sequence, bool) or sequence <= 0:
        raise err("release.json sequence must be a positive integer")
    _parse_iso_datetime(doc.get("created_at"), "release.json created_at", err)
    targets = doc.get("targets")
    if not isinstance(targets, dict) or not targets:
        raise err("release.json targets must be a non-empty object")
    for profile, entry in targets.items():
        if not isinstance(profile, str) or not profile or any(
            ch.isspace() or ch == "/" or ch == "\\" for ch in profile
        ):
            raise err(f"release.json invalid target profile {profile!r}")
        if not isinstance(entry, dict):
            raise err(f"release.json target {profile} entry must be an object")
        if set(entry) != TARGET_ENTRY_KEYS:
            raise err(f"release.json target {profile} entry fields are invalid")
        if entry.get("profile") != profile:
            raise err(f"release.json target {profile} profile mismatch")
        for key in ("target", "arch", "platform", "abi"):
            if not isinstance(entry.get(key), str) or not entry[key]:
                raise err(f"release.json target {profile} invalid {key}")
        if entry["arch"] not in ("x86_64", "aarch64"):
            raise err(f"release.json target {profile} invalid arch {entry['arch']!r}")
        if not CHANNEL_RE.fullmatch(entry["platform"]) or not CHANNEL_RE.fullmatch(entry["abi"]):
            raise err(f"release.json target {profile} invalid platform/abi")
        if not COMMIT_RE.fullmatch(str(entry.get("recipes_commit", ""))):
            raise err(f"release.json target {profile} invalid recipes_commit")
        if not SHA_RE.fullmatch(str(entry.get("sdk_sha256", ""))):
            raise err(f"release.json target {profile} invalid sdk_sha256")
        expected_index = f"{entry['arch']}/{entry['platform']}/{entry['abi']}/INDEX.v2"
        if entry.get("index") != expected_index:
            raise err(f"release.json target {profile} invalid index path {entry.get('index')!r}")
        if not SHA_RE.fullmatch(str(entry.get("index_sha256", ""))):
            raise err(f"release.json target {profile} invalid index_sha256")
    return doc


def _meta_matches(meta: dict[str, str], *, snapshot: str, channel: str, profile: str,
                  arch: str, platform: str, abi: str, err: type[Exception] = VerifyError) -> None:
    expected = {
        "format": "2",
        "snapshot": snapshot,
        "channel": channel,
        "target": profile,
        "arch": arch,
        "platform": platform,
        "abi": abi,
    }
    for key, value in expected.items():
        if meta.get(key) != value:
            raise err(
                f"INDEX.v2 metadata {key}={meta.get(key)!r} does not match expected {value!r}"
            )
    if set(meta) != set(expected):
        raise err(f"INDEX.v2 metadata has unexpected fields {sorted(meta)}")


# ── package / object validation ────────────────────────────────────────────

def _validate_records_common(
    records: list[dict[str, Any]],
    policy: dict[str, Any],
    load_object: Callable[[dict[str, Any]], bytes],
    err: type[Exception],
    *,
    geometry: dict[str, Any] | None = None,
) -> list[dict[str, Any]]:
    allowed = set(policy["allowed_licenses"])
    infos: list[dict[str, Any]] = []
    path_owner: dict[str, str] = {}
    by_name: dict[str, list[dict[str, Any]]] = {}
    dep_graph: dict[str, set[str]] = {}
    conflict_specs: list[tuple[str, str, str | None, str | None]] = []

    for rec in records:
        name = rec["name"]
        if geometry is not None:
            rec_arch = rec.get("arch")
            rec_platform = rec.get("platform")
            rec_abi = rec.get("abi")
            if rec_arch not in ("any", geometry["arch"]):
                raise err(
                    f"package {name}: architecture {rec_arch!r} does not match target {geometry['arch']!r}"
                )
            if rec_platform not in ("any", geometry["platform"]):
                raise err(
                    f"package {name}: platform {rec_platform!r} does not match target {geometry['platform']!r}"
                )
            if rec_abi not in ("any", geometry["abi"]):
                raise err(
                    f"package {name}: abi {rec_abi!r} does not match target {geometry['abi']!r}"
                )
        data = load_object(rec)
        try:
            verified = v2.verify_package_object(data, rec)
        except v2.V2Error as exc:
            raise err(f"invalid package {name}: {exc}") from exc
        pkginfo = verified["pkginfo"]
        if pkginfo.get("test_only") == "1":
            raise err(f"unauthorized content: test-only package {name}")
        license_name = pkginfo.get("license", "")
        if not isinstance(license_name, str) or license_name not in allowed:
            raise err(
                f"unauthorized content: license {license_name!r} for package {name} is not allowed"
            )
        for entry in list(verified["files"]) + list(verified["links"]):
            path = entry["path"]
            owner = path_owner.get(path)
            if owner is not None:
                raise err(f"path ownership conflict: {path} is provided by {owner} and {name}")
            path_owner[path] = name

        deps: list[tuple[str, str | None, str | None]] = []
        if rec.get("deps") and rec["deps"] != "-":
            for token in rec["deps"].split(","):
                try:
                    deps.append(v2.parse_dep_token(token))
                except v2.V2Error as exc:
                    raise err(f"package {name}: invalid dependency {token!r}: {exc}") from exc
        conflicts: list[tuple[str, str | None, str | None]] = []
        if rec.get("conflicts") and rec["conflicts"] != "-":
            for token in rec["conflicts"].split(","):
                try:
                    parsed = v2.parse_dep_token(token)
                except v2.V2Error as exc:
                    raise err(f"package {name}: invalid conflict {token!r}: {exc}") from exc
                conflicts.append(parsed)
                conflict_specs.append((name, *parsed))
        dep_graph.setdefault(name, set())
        for dep_name, _op, _wanted in deps:
            dep_graph[name].add(dep_name)
        by_name.setdefault(name, []).append(rec)
        infos.append({
            "record": rec,
            "pkginfo": pkginfo,
            "files": verified["files"],
            "links": verified["links"],
            "deps": deps,
            "conflicts": conflicts,
        })

    for info in infos:
        name = info["record"]["name"]
        for dep_name, op, wanted in info["deps"]:
            candidates = by_name.get(dep_name)
            if not candidates:
                raise err(f"missing dependency {dep_name} required by package {name}")
            if not any(v2.dep_satisfied(rec["version"], op, wanted) for rec in candidates):
                raise err(
                    f"dependency {dep_name} {op or ''}{wanted or ''} required by package {name} is not satisfied"
                )
    for self_name, other, op, wanted in conflict_specs:
        if other == self_name:
            continue
        for rec in by_name.get(other, []):
            if v2.dep_satisfied(rec["version"], op, wanted):
                raise err(
                    f"package {self_name} conflicts with selected package {other} {rec['version']}"
                )

    # Reject dependency cycles at package-name level.
    state: dict[str, int] = {}

    def visit(node: str, stack: list[str]) -> None:
        if state.get(node) == 1:
            cycle = " -> ".join(stack + [node])
            raise err(f"dependency cycle detected: {cycle}")
        if state.get(node) == 2:
            return
        state[node] = 1
        for dep in sorted(dep_graph.get(node, set())):
            if dep in dep_graph:
                visit(dep, stack + [node])
        state[node] = 2

    for node in sorted(dep_graph):
        visit(node, [])
    return infos


def _normalize_identity(ident: Any) -> dict[str, Any]:
    if not isinstance(ident, dict):
        raise ReleaseError("package identity must be an object")
    result: dict[str, Any] = {}
    for field in IDENTITY_FIELDS:
        if field not in ident:
            raise ReleaseError(f"package identity missing {field}")
        value = ident[field]
        if field == "revision":
            if not isinstance(value, int) or isinstance(value, bool) or value <= 0:
                raise ReleaseError(f"package identity invalid revision {value!r}")
            result[field] = value
        else:
            if not isinstance(value, str) or not value:
                raise ReleaseError(f"package identity invalid {field} {value!r}")
            result[field] = value
    return result


def identity_record_path(store: str | os.PathLike[str], ident: dict[str, Any]) -> Path:
    fields = _normalize_identity(ident)
    canonical = json.dumps(fields, sort_keys=True, separators=(",", ":")).encode("utf-8")
    return Path(store) / "identities" / f"{_sha256_bytes(canonical)}.json"


def _identity_document(record: dict[str, Any], snapshot: str) -> dict[str, Any]:
    return {
        "format": 1,
        "identity": _normalize_identity(record),
        "sha256": record["sha256"],
        "manifest_sha256": record["manifest_sha256"],
        "size": record["size"],
        "snapshot": snapshot,
    }


def _check_identity_records(
    store: Path,
    records: list[dict[str, Any]],
    snapshot: str,
    trust_keys: list[dict[str, str]],
    *,
    err: type[Exception] = ReleaseError,
    require_existing: bool = False,
) -> list[tuple[Path, dict[str, Any], bool]]:
    """Validate content binding of package identities.

    Returns (path, document, exists) tuples.  Different content for the same
    identity is always rejected, even across snapshots.
    """
    planned: list[tuple[Path, dict[str, Any], bool]] = []
    for rec in records:
        path = identity_record_path(store, rec)
        doc = _identity_document(rec, snapshot)
        if not path.exists():
            if require_existing:
                raise err(f"missing identity record for package {rec['name']} at {path}")
            planned.append((path, doc, False))
            continue
        existing = _read_json_file(path, "identity record", err)
        if not isinstance(existing, dict) or existing.get("format") != 1:
            raise err(f"identity record {path} is corrupt")
        if existing.get("identity") != doc["identity"] or any(
            existing.get(key) != doc[key] for key in ("sha256", "manifest_sha256", "size")
        ):
            raise err(
                f"identity content conflict for package {rec['name']} "
                f"{rec['version']} rev {rec['revision']}: digest/content changed"
            )
        planned.append((path, doc, True))
    return planned


def _store_object_path(store: Path, digest: str) -> Path:
    return store / "objects" / "sha256" / digest


def _write_store_object(store: Path, digest: str, data: bytes) -> bool:
    if _sha256_bytes(data) != digest:
        raise ReleaseError(f"refusing to store object {digest}: content digest mismatch")
    path = _store_object_path(store, digest)
    if path.is_file():
        if _sha256_file(path) != digest:
            raise ReleaseError(f"store object {digest} is corrupted")
        return False
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=f".{digest}.", suffix=".tmp", dir=str(path.parent))
    tmp = Path(tmp_name)
    try:
        with os.fdopen(fd, "wb") as handle:
            handle.write(data)
            handle.flush()
            os.fsync(handle.fileno())
        os.chmod(tmp, 0o644)
        if _sha256_file(tmp) != digest:
            raise ReleaseError(f"temporary object {digest} digest mismatch")
        os.replace(tmp, path)
        _fsync_dir(path.parent)
    finally:
        with contextlib.suppress(FileNotFoundError):
            tmp.unlink()
    return True


# ── local snapshot validation (publish input) ──────────────────────────────

def _validate_local_repo(
    repo: Path,
    profile: str,
    target_entry: dict[str, Any],
    policy: dict[str, Any],
) -> dict[str, Any]:
    repo = Path(repo)
    if not repo.is_dir():
        raise ReleaseError(f"local repository directory does not exist: {repo}")
    release_path = repo / "release.json"
    if not release_path.is_file():
        raise ReleaseError(f"local repository missing release.json: {repo}")
    data = _read_json_file(release_path, "local release.json")
    if not isinstance(data, dict):
        raise ReleaseError("local release.json must be an object")
    if data.get("local_override"):
        raise ReleaseError(
            f"local override repository is forbidden for release publishing: {repo}"
        )
    if data.get("format") != 2 or isinstance(data.get("format"), bool):
        raise ReleaseError("local release.json format must be 2")
    if data.get("channel") != "local":
        raise ReleaseError(f"local repository channel must be 'local', got {data.get('channel')!r}")
    snapshot = data.get("snapshot")
    if not isinstance(snapshot, str) or not snapshot.startswith("local-"):
        raise ReleaseError(f"local repository snapshot must start with 'local-', got {snapshot!r}")
    if not signing.SNAPSHOT_RE.fullmatch(snapshot):
        raise ReleaseError(f"local repository has invalid snapshot id {snapshot!r}")
    build_profile = target_entry.get("build_profile", profile)
    if data.get("target") != build_profile:
        raise ReleaseError(
            f"local repository target {data.get('target')!r} does not match profile {build_profile!r}"
        )
    for key in ("arch", "platform", "abi"):
        if data.get(key) != target_entry[key]:
            raise ReleaseError(
                f"cross-platform local repository for {profile}: {key} {data.get(key)!r} "
                f"does not match lock {target_entry[key]!r}"
            )
    if data.get("index") != "INDEX.v2":
        raise ReleaseError("local repository release index must be INDEX.v2")
    index_sha = data.get("index_sha256")
    if not isinstance(index_sha, str) or not SHA_RE.fullmatch(index_sha):
        raise ReleaseError("local repository release has invalid index_sha256")
    index_path = repo / "INDEX.v2"
    if not index_path.is_file():
        raise MissingPackageError(f"missing INDEX.v2 in local repository: {repo}")
    index_bytes = index_path.read_bytes()
    if _sha256_bytes(index_bytes) != index_sha:
        raise ReleaseError("local repository INDEX.v2 digest does not match release.json")
    try:
        meta, records = v2.parse_index_v2(index_bytes)
    except v2.V2Error as exc:
        raise ReleaseError(f"invalid local INDEX.v2: {exc}") from exc
    _meta_matches(
        meta,
        snapshot=snapshot,
        channel="local",
        profile=build_profile,
        arch=target_entry["arch"],
        platform=target_entry["platform"],
        abi=target_entry["abi"],
        err=ReleaseError,
    )

    lock_packages = target_entry["packages"]
    by_name: dict[str, dict[str, Any]] = {}
    for rec in records:
        name = rec["name"]
        if name in by_name:
            raise ReleaseError(f"local repository contains duplicate package {name}")
        locked = lock_packages.get(name)
        if locked is None:
            raise UnauthorizedContentError(
                f"unauthorized package {name}: not present in lock target {profile}"
            )
        if rec["version"] != locked["version"] or rec["revision"] != locked["revision"]:
            raise ReleaseError(
                f"package {name} identity {rec['version']} rev {rec['revision']} does not match "
                f"lock {locked['version']} rev {locked['revision']}"
            )
        by_name[name] = rec
    for name in sorted(lock_packages):
        locked = lock_packages[name]
        publishable = locked.get("publish", True) is not False
        if name in by_name and not publishable:
            raise UnauthorizedContentError(
                f"local repository package {name} is marked non-publishable in lock for {profile}"
            )
        if publishable and name not in by_name:
            raise MissingPackageError(f"missing package {name} in local repository for {profile}")

    object_paths: dict[str, Path] = {}

    def load_object(rec: dict[str, Any]) -> bytes:
        digest = rec["sha256"]
        path = repo / "objects" / "sha256" / digest
        if not path.is_file():
            raise MissingPackageError(
                f"missing package object {digest} for package {rec['name']}"
            )
        data_bytes = path.read_bytes()
        if _sha256_bytes(data_bytes) != digest:
            raise ReleaseError(
                f"package object digest mismatch for {rec['name']}: {digest}"
            )
        object_paths[digest] = path
        return data_bytes

    infos = _validate_records_common(
        records,
        policy,
        load_object,
        ReleaseError,
        geometry=target_entry,
    )
    return {
        "profile": profile,
        "repo": repo,
        "lock_target": target_entry,
        "records": records,
        "infos": infos,
        "object_paths": object_paths,
    }


def _validate_candidate_manifests(
    manifests: list[dict[str, Any]] | None,
    lock: dict[str, Any],
    validated: dict[str, dict[str, Any]],
    policy: dict[str, Any],
    *,
    external_config: Path | None = None,
) -> None:
    if manifests is None:
        manifests = []
    if not isinstance(manifests, list):
        raise ReleaseError("candidate_manifests must be a list")
    ext_packaging_revs: dict[str, int] = {}
    ext_cfg_path = (
        external_config
        if external_config is not None
        else Path(__file__).resolve().parents[2] / "config" / "packages" / "external.json"
    )
    ext_output_map: dict[str, list[str]] = {}
    if ext_cfg_path.is_file():
        ext_packaging_revs = _common.load_external_packaging_revisions(
            ext_cfg_path, error_cls=ReleaseError
        )
        ext_output_map = _common.load_external_package_output_map(
            ext_cfg_path, error_cls=ReleaseError
        )
    allowed_licenses = set(policy["allowed_licenses"])
    normalized: list[dict[str, Any]] = []
    for manifest in manifests:
        if not isinstance(manifest, dict):
            raise ReleaseError("candidate manifest must be an object")
        if manifest.get("format") != 1 or isinstance(manifest.get("format"), bool):
            raise ReleaseError("candidate manifest format must be 1")
        for key in (
            "recipes_commit", "sdk_sha256", "target", "arch", "platform", "abi", "profile",
        ):
            if not isinstance(manifest.get(key), str) or not manifest[key]:
                raise ReleaseError(f"candidate manifest missing/invalid {key}")
        if not COMMIT_RE.fullmatch(manifest["recipes_commit"]):
            raise ReleaseError("candidate manifest has invalid recipes_commit")
        if not SHA_RE.fullmatch(manifest["sdk_sha256"]):
            raise ReleaseError("candidate manifest has invalid sdk_sha256")
        packages = manifest.get("packages")
        if not isinstance(packages, dict):
            raise ReleaseError("candidate manifest packages must be an object")
        for pkg_name, entry in packages.items():
            if not isinstance(entry, dict):
                raise ReleaseError(f"candidate manifest package {pkg_name} must be an object")
            if entry.get("name") != pkg_name:
                raise ReleaseError(f"candidate manifest package name mismatch for {pkg_name}")
            if not isinstance(entry.get("version"), str) or not entry["version"]:
                raise ReleaseError(f"candidate manifest package {pkg_name} missing version")
            revision = entry.get("revision")
            if not isinstance(revision, int) or isinstance(revision, bool) or revision <= 0:
                raise ReleaseError(f"candidate manifest package {pkg_name} invalid revision")
            for key in ("recipe_digest", "source_digest"):
                if not isinstance(entry.get(key), str) or not SHA_RE.fullmatch(entry[key]):
                    raise ReleaseError(
                        f"candidate manifest package {pkg_name} invalid {key}"
                    )
            if not isinstance(entry.get("license"), str) or not entry["license"]:
                raise ReleaseError(f"candidate manifest package {pkg_name} missing license")
        normalized.append(manifest)

    for profile in sorted(validated):
        data = validated[profile]
        target_entry = data["lock_target"]
        lock_packages = target_entry["packages"]
        pkginfo_by_name = {info["record"]["name"]: info["pkginfo"] for info in data["infos"]}
        for name in sorted(lock_packages):
            locked = lock_packages[name]
            if locked.get("source") != "external":
                continue
            if locked.get("publish", True) is False:
                continue
            matching_target = [
                m for m in normalized
                if m["profile"] == profile
                and m["target"] == target_entry["target"]
                and m["arch"] == target_entry["arch"]
                and m["platform"] == target_entry["platform"]
                and m["abi"] == target_entry["abi"]
            ]
            if not matching_target:
                raise ReleaseError(
                    f"external package {name}: missing candidate manifest for target {profile}"
                )
            matching_release = [
                m for m in matching_target
                if m["recipes_commit"] == target_entry["recipes_commit"]
                and m["sdk_sha256"] == target_entry["sdk_sha256"]
            ]
            if not matching_release:
                raise ReleaseError(
                    f"external package {name}: candidate manifest recipes_commit or sdk_sha256 mismatch"
                )
            selected: dict[str, Any] | None = None
            mismatch: str | None = None
            for manifest in matching_release:
                entry = manifest["packages"].get(name)
                if entry is None:
                    continue
                # Resolve per-output offset first; if keyed by upstream package name
                # in packages.lock.json, check all its outputs in external.json.
                if name in ext_packaging_revs:
                    pkg_rev = ext_packaging_revs[name]
                else:
                    outs = ext_output_map.get(name, [])
                    nonzero = {ext_packaging_revs.get(o, 0) for o in outs if ext_packaging_revs.get(o, 0) > 0}
                    if len(nonzero) > 1:
                        raise ReleaseError(
                            f"external package {name}: conflicting packaging_revision across outputs {outs}"
                        )
                    pkg_rev = next(iter(nonzero), 0)
                expected_cand_rev = _common.upstream_revision_from_effective(
                    locked["revision"], pkg_rev, error_cls=ReleaseError
                )
                if entry["version"] != locked["version"] or entry["revision"] != expected_cand_rev:
                    mismatch = "package version/revision"
                    continue
                if entry["recipe_digest"] != locked["recipe_digest"]:
                    raise ReleaseError(
                        f"external package {name}: candidate manifest recipe_digest mismatch"
                    )
                if entry["source_digest"] != locked["source_digest"]:
                    raise ReleaseError(
                        f"external package {name}: candidate manifest source_digest mismatch"
                    )
                if entry["license"] not in allowed_licenses:
                    raise UnauthorizedContentError(
                        f"external package {name}: unauthorized license {entry['license']!r} in candidate manifest"
                    )
                pkginfo_license = pkginfo_by_name.get(name, {}).get("license")
                if pkginfo_license is not None and pkginfo_license != entry["license"]:
                    raise ReleaseError(
                        f"external package {name}: candidate manifest license {entry['license']!r} "
                        f"does not match package license {pkginfo_license!r}"
                    )
                selected = entry
                break
            if selected is None:
                if mismatch:
                    raise ReleaseError(
                        f"external package {name}: candidate manifest {mismatch} mismatch"
                    )
                raise ReleaseError(
                    f"external package {name}: missing candidate manifest package entry"
                )


# ── snapshot verification ──────────────────────────────────────────────────

def _verify_snapshot_target(
    store: Path,
    snapshot: str,
    profile: str,
    entry: dict[str, Any],
    policy: dict[str, Any],
) -> dict[str, Any]:
    snap_dir = store / "snapshots" / snapshot
    index_path = snap_dir / entry["index"]
    if not index_path.is_file():
        raise VerifyError(f"snapshot {snapshot} target {profile}: missing {entry['index']}")
    index_bytes = index_path.read_bytes()
    if _sha256_bytes(index_bytes) != entry["index_sha256"]:
        raise VerifyError(
            f"snapshot {snapshot} target {profile}: INDEX.v2 digest mismatch"
        )
    try:
        meta, records = v2.parse_index_v2(index_bytes)
    except v2.V2Error as exc:
        raise VerifyError(f"snapshot {snapshot} target {profile}: invalid INDEX.v2: {exc}") from exc
    _meta_matches(
        meta,
        snapshot=snapshot,
        channel="snapshot",
        profile=profile,
        arch=entry["arch"],
        platform=entry["platform"],
        abi=entry["abi"],
        err=VerifyError,
    )

    def load_object(rec: dict[str, Any]) -> bytes:
        digest = rec["sha256"]
        path = _store_object_path(store, digest)
        if not path.is_file():
            raise VerifyError(f"missing package object {digest} for package {rec['name']}")
        data = path.read_bytes()
        if _sha256_bytes(data) != digest:
            raise VerifyError(f"package object digest mismatch for {rec['name']}: {digest}")
        return data

    _validate_records_common(records, policy, load_object, VerifyError, geometry=entry)
    _check_identity_records(
        store, records, snapshot, [], err=VerifyError, require_existing=True
    )
    return {
        "entry": entry,
        "meta": meta,
        "records": records,
        "index_sha256": entry["index_sha256"],
    }


def _verify_snapshot(
    store: Path,
    snapshot: str,
    trust: list[dict[str, str]],
    policy: dict[str, Any],
) -> dict[str, Any]:
    snapshot = _validate_snapshot_id(snapshot)
    snap_dir = store / "snapshots" / snapshot
    release_path = snap_dir / "release.json"
    sig_path = snap_dir / "release.sig"
    if not release_path.is_file() or not sig_path.is_file():
        raise VerifyError(f"snapshot {snapshot}: missing release.json or release.sig")
    release_bytes = release_path.read_bytes()
    sig_bytes = sig_path.read_bytes()
    try:
        signing.verify_release_signature(sig_bytes, release_bytes, trust)
    except signing.SigningError as exc:
        raise VerifyError(f"snapshot {snapshot}: invalid release signature: {exc}") from exc
    doc = _parse_release_doc(release_bytes, VerifyError)
    if doc["snapshot"] != snapshot:
        raise VerifyError(
            f"snapshot {snapshot}: release.json snapshot {doc['snapshot']!r} mismatch"
        )
    targets: dict[str, dict[str, Any]] = {}
    for profile in sorted(doc["targets"]):
        targets[profile] = _verify_snapshot_target(
            store, snapshot, profile, doc["targets"][profile], policy
        )
    return {
        "snapshot": snapshot,
        "release": doc,
        "release_sha256": _sha256_bytes(release_bytes),
        "targets": targets,
    }


# ── channel pointer helpers ────────────────────────────────────────────────

def _current_path(store: Path, channel: str, arch: str, platform: str, abi: str) -> Path:
    return store / "channels" / channel / arch / platform / abi / "current"


def _verify_current_bytes(
    data: bytes,
    path: Path,
    trust: list[dict[str, str]],
    channel: str,
    geometry: tuple[str, str, str] | None = None,
) -> dict[str, Any]:
    try:
        parsed = signing.verify_channel_current(data, trust, expected_channel=channel)
    except signing.SigningError as exc:
        raise VerifyError(f"channel pointer {path}: {exc}") from exc
    payload = parsed["payload"]
    if geometry is not None:
        actual = (payload["arch"], payload["platform"], payload["abi"])
        if actual != geometry:
            raise VerifyError(
                f"channel pointer {path}: target mismatch payload={actual} path={geometry}"
            )
    return parsed


def verify_channel(
    store: str | os.PathLike[str],
    target: str,
    channel: str,
    trust_keys: list[dict[str, str]],
    policy: dict[str, Any],
) -> dict[str, Any]:
    store = Path(store)
    policy = _validate_policy(policy)
    trust = _validate_trust(trust_keys)
    if channel not in signing.CHANNELS:
        raise VerifyError(f"official channel must be testing or stable, got {channel!r}")
    if not isinstance(target, str) or not target:
        raise VerifyError("verify target must be a non-empty profile name")
    channel_root = store / "channels" / channel
    candidates = sorted(channel_root.glob("*/*/*/current")) if channel_root.is_dir() else []
    if not candidates:
        raise VerifyError(f"no signed channel pointer found for channel {channel}")
    last_error: Exception | None = None
    for path in candidates:
        rel = path.relative_to(channel_root).parts
        if len(rel) != 4 or rel[3] != "current":
            continue
        arch, platform, abi = rel[0], rel[1], rel[2]
        try:
            data = path.read_bytes()
        except OSError as exc:
            raise VerifyError(f"cannot read channel pointer {path}: {exc}") from exc
        parsed = _verify_current_bytes(data, path, trust, channel, (arch, platform, abi))
        payload = parsed["payload"]
        snapshot = payload["snapshot"]
        snap_info = _verify_snapshot(store, snapshot, trust, policy)
        if payload["release_sha256"] != snap_info["release_sha256"]:
            raise VerifyError(
                f"channel pointer {path}: release_sha256 does not match snapshot {snapshot}"
            )
        matching_profiles = [
            profile
            for profile, entry in snap_info["release"]["targets"].items()
            if (entry["arch"], entry["platform"], entry["abi"]) == (arch, platform, abi)
        ]
        if target not in matching_profiles:
            last_error = VerifyError(
                f"target {target!r} is not provided by snapshot {snapshot} for this channel pointer"
            )
            continue
        entry = snap_info["release"]["targets"][target]
        if (entry["arch"], entry["platform"], entry["abi"]) != (
            payload["arch"], payload["platform"], payload["abi"]
        ):
            raise VerifyError(
                f"channel pointer {path}: target geometry does not match snapshot entry"
            )
        target_info = snap_info["targets"][target]
        return {
            "current": payload,
            "current_key_id": parsed["key_id"],
            "release": snap_info["release"],
            "release_sha256": snap_info["release_sha256"],
            "index_meta": target_info["meta"],
            "index_sha256": target_info["index_sha256"],
            "records": target_info["records"],
            "target": entry,
            "snapshot": snapshot,
        }
    if last_error is not None:
        raise last_error
    raise VerifyError(f"no verified channel pointer for target {target!r} on channel {channel!r}")


# ── publish ────────────────────────────────────────────────────────────────

def _inspect_existing_snapshot(
    store: Path,
    snapshot: str,
    release_bytes: bytes,
    index_by_profile: dict[str, bytes],
    doc_targets: dict[str, Any],
    trust: list[dict[str, str]],
) -> bool:
    final = store / "snapshots" / snapshot
    if not final.exists():
        return False
    if not final.is_dir():
        raise SnapshotError(f"snapshot path {final} exists and is not a directory")
    release_path = final / "release.json"
    sig_path = final / "release.sig"
    if not release_path.is_file() or not sig_path.is_file():
        raise SnapshotError(f"snapshot {snapshot} is incomplete")
    existing = release_path.read_bytes()
    if existing != release_bytes:
        raise SnapshotError(f"snapshot {snapshot} already exists with different content")
    try:
        signing.verify_release_signature(sig_path.read_bytes(), existing, trust)
    except signing.SigningError as exc:
        raise VerifyError(f"snapshot {snapshot}: existing signature invalid: {exc}") from exc
    for profile, index_bytes in index_by_profile.items():
        entry = doc_targets[profile]
        path = final / entry["index"]
        if not path.is_file() or path.read_bytes() != index_bytes:
            raise SnapshotError(f"snapshot {snapshot} target {profile}: INDEX.v2 differs")
    return True


def publish(
    store: str | os.PathLike[str],
    lock: dict[str, Any],
    target_repos: dict[str, str | os.PathLike[str]],
    snapshot: str,
    sequence: int,
    channel: str,
    key: dict[str, Any],
    trust_keys: list[dict[str, str]],
    policy: dict[str, Any],
    candidate_manifests: list[dict[str, Any]] | None = None,
    created_at: str | None = None,
    external_config: Path | None = None,
) -> dict[str, Any]:
    store = Path(store)
    if os.environ.get("PACKAGES_DIR"):
        raise ReleaseError(
            "local override via PACKAGES_DIR is forbidden for release publishing"
        )
    policy = _validate_policy(policy)
    trust = _validate_trust(trust_keys)
    if channel not in signing.CHANNELS:
        raise PolicyError(f"official channel must be testing or stable, got {channel!r}")
    signing_key = _validate_key(key, channel, trust)
    snapshot = _validate_snapshot_id(snapshot)
    if not isinstance(sequence, int) or isinstance(sequence, bool) or sequence <= 0:
        raise SequenceError("publish sequence must be a positive integer")
    if not isinstance(lock, dict):
        raise ReleaseError("lock must be an object")
    try:
        lock = plan_mod.validate_lock(lock)
    except plan_mod.PlanError as exc:
        raise ReleaseError(f"invalid lock: {exc}") from exc
    lock_targets = lock["targets"]
    if not isinstance(target_repos, dict) or set(target_repos) != set(lock_targets):
        raise ReleaseError(
            "target_repos must provide exactly the targets declared by the lock: "
            f"lock={sorted(lock_targets)} repos={sorted(target_repos) if isinstance(target_repos, dict) else target_repos!r}"
        )
    if created_at is None:
        created_at = _utc_now()
    else:
        _parse_iso_datetime(created_at, "created_at")

    validated: dict[str, dict[str, Any]] = {}
    for profile in sorted(lock_targets):
        target_entry = lock_targets[profile]
        mode = target_entry.get("mode", "release")
        variant = target_entry.get("variant", "normal")
        if mode != "release" or variant != "normal":
            raise ReleaseError(
                f"target {profile}: local override build mode={mode!r} variant={variant!r} "
                "is forbidden for release publishing"
            )
        validated[profile] = _validate_local_repo(
            Path(target_repos[profile]), profile, target_entry, policy
        )

    _validate_candidate_manifests(candidate_manifests, lock, validated, policy, external_config=external_config)

    # Build immutable snapshot indexes and release document.
    doc_targets: dict[str, dict[str, Any]] = {}
    index_by_profile: dict[str, bytes] = {}
    target_records: dict[str, list[dict[str, Any]]] = {}
    target_geometry: dict[str, tuple[str, str, str]] = {}
    package_names: set[str] = set()
    for profile in sorted(validated):
        data = validated[profile]
        target_entry = data["lock_target"]
        meta = {
            "format": "2",
            "snapshot": snapshot,
            "channel": "snapshot",
            "target": profile,
            "arch": target_entry["arch"],
            "platform": target_entry["platform"],
            "abi": target_entry["abi"],
        }
        try:
            index_bytes = v2.write_index_v2(data["records"], meta)
        except v2.V2Error as exc:
            raise ReleaseError(f"target {profile}: cannot build INDEX.v2: {exc}") from exc
        index_sha = _sha256_bytes(index_bytes)
        doc_targets[profile] = {
            "profile": profile,
            "target": target_entry["target"],
            "arch": target_entry["arch"],
            "platform": target_entry["platform"],
            "abi": target_entry["abi"],
            "recipes_commit": target_entry["recipes_commit"],
            "sdk_sha256": target_entry["sdk_sha256"],
            "index": f"{target_entry['arch']}/{target_entry['platform']}/{target_entry['abi']}/INDEX.v2",
            "index_sha256": index_sha,
        }
        index_by_profile[profile] = index_bytes
        target_records[profile] = data["records"]
        target_geometry[profile] = (
            target_entry["arch"], target_entry["platform"], target_entry["abi"]
        )
        for rec in data["records"]:
            package_names.add(rec["name"])

    release_doc = {
        "format": 2,
        "channel": "snapshot",
        "snapshot": snapshot,
        "sequence": sequence,
        "created_at": created_at,
        "targets": doc_targets,
    }
    release_bytes = _serialize_release_doc(release_doc)
    # Validate our own serialized document before signing.
    _parse_release_doc(release_bytes, ReleaseError)
    release_sha = _sha256_bytes(release_bytes)
    release_sig = signing.make_release_signature(release_bytes, signing_key)

    result: dict[str, Any] = {
        "snapshot": snapshot,
        "sequence": sequence,
        "channel": channel,
        "release_sha256": release_sha,
        "packages": sorted(package_names),
        "targets": {
            profile: {
                "arch": doc_targets[profile]["arch"],
                "platform": doc_targets[profile]["platform"],
                "abi": doc_targets[profile]["abi"],
                "index_sha256": doc_targets[profile]["index_sha256"],
                "packages": sorted(rec["name"] for rec in target_records[profile]),
            }
            for profile in sorted(doc_targets)
        },
        "currents": {},
    }

    with _store_lock(store):
        snapshot_exists = _inspect_existing_snapshot(
            store, snapshot, release_bytes, index_by_profile, doc_targets, trust
        )
        all_records = [rec for profile in sorted(target_records) for rec in target_records[profile]]
        identity_plan = _check_identity_records(store, all_records, snapshot, trust)

        # Check each target's channel sequence before any writes.
        current_actions: dict[str, dict[str, Any]] = {}
        for profile in sorted(validated):
            arch, platform, abi = target_geometry[profile]
            current_path = _current_path(store, channel, arch, platform, abi)
            payload = {
                "format": 2,
                "channel": channel,
                "arch": arch,
                "platform": platform,
                "abi": abi,
                "sequence": sequence,
                "snapshot": snapshot,
                "release_sha256": release_sha,
            }
            current_bytes = signing.make_channel_current(payload, signing_key)
            if current_path.exists():
                if not current_path.is_file():
                    raise VerifyError(f"channel pointer {current_path} is not a file")
                parsed = _verify_current_bytes(
                    current_path.read_bytes(), current_path, trust, channel, (arch, platform, abi)
                )
                existing_payload = parsed["payload"]
                if sequence < existing_payload["sequence"]:
                    raise SequenceError(
                        f"channel {channel} target {profile}: sequence rollback "
                        f"{sequence} < {existing_payload['sequence']}"
                    )
                if sequence == existing_payload["sequence"]:
                    if (
                        existing_payload["snapshot"] == snapshot
                        and existing_payload["release_sha256"] == release_sha
                    ):
                        if not snapshot_exists:
                            raise VerifyError(
                                f"channel pointer references missing snapshot {snapshot}"
                            )
                        current_actions[profile] = {
                            "path": current_path,
                            "payload": existing_payload,
                            "write": None,
                        }
                        continue
                    raise SequenceError(
                        f"channel {channel} target {profile}: sequence {sequence} already used "
                        "with a different payload"
                    )
            current_actions[profile] = {
                "path": current_path,
                "payload": payload,
                "write": current_bytes,
            }

        # 1. Upload immutable objects (verify existing content, fail closed).
        for profile in sorted(validated):
            data = validated[profile]
            for rec in data["records"]:
                digest = rec["sha256"]
                path = data["object_paths"].get(digest)
                if path is None:
                    path = data["repo"] / "objects" / "sha256" / digest
                if not path.is_file():
                    raise MissingPackageError(
                        f"missing package object {digest} for package {rec['name']}"
                    )
                _write_store_object(store, digest, path.read_bytes())

        # 2. Write the immutable snapshot directory atomically.
        if not snapshot_exists:
            snapshots_dir = store / "snapshots"
            snapshots_dir.mkdir(parents=True, exist_ok=True)
            tmp_dir = Path(tempfile.mkdtemp(prefix=f".{snapshot}.", dir=str(snapshots_dir)))
            try:
                os.chmod(tmp_dir, 0o755)
                for profile in sorted(validated):
                    entry = doc_targets[profile]
                    target_dir = tmp_dir / Path(entry["index"]).parent
                    target_dir.mkdir(parents=True, exist_ok=True)
                    index_file = target_dir / "INDEX.v2"
                    index_file.write_bytes(index_by_profile[profile])
                    os.chmod(index_file, 0o644)
                    with index_file.open("rb") as handle:
                        os.fsync(handle.fileno())
                    _fsync_dir(target_dir)
                release_file = tmp_dir / "release.json"
                release_file.write_bytes(release_bytes)
                os.chmod(release_file, 0o644)
                with release_file.open("rb") as handle:
                    os.fsync(handle.fileno())
                sig_file = tmp_dir / "release.sig"
                sig_file.write_bytes(release_sig)
                os.chmod(sig_file, 0o644)
                with sig_file.open("rb") as handle:
                    os.fsync(handle.fileno())
                _fsync_dir(tmp_dir)
                os.rename(tmp_dir, snapshots_dir / snapshot)
                _fsync_dir(snapshots_dir)
            except Exception:
                shutil.rmtree(tmp_dir, ignore_errors=True)
                raise

        # 3. Register identity bindings (same identity+content only).
        identities_dir = store / "identities"
        identities_dir.mkdir(parents=True, exist_ok=True)
        for path, doc, exists in identity_plan:
            if exists:
                continue
            payload = (json.dumps(doc, indent=2, sort_keys=True) + "\n").encode("utf-8")
            _atomic_write(path, payload)

        # 4. Conditionally replace channel pointers last.
        for profile in sorted(validated):
            action = current_actions[profile]
            if action["write"] is not None:
                _atomic_write(action["path"], action["write"])
            result["currents"][profile] = action["payload"]
    return result


# ── promote ────────────────────────────────────────────────────────────────

def promote(
    store: str | os.PathLike[str],
    snapshot: str,
    sequence: int,
    channel: str,
    key: dict[str, Any],
    trust_keys: list[dict[str, str]],
    policy: dict[str, Any],
) -> dict[str, Any]:
    store = Path(store)
    policy = _validate_policy(policy)
    trust = _validate_trust(trust_keys)
    if channel not in signing.CHANNELS:
        raise PolicyError(f"promotion channel must be testing or stable, got {channel!r}")
    signing_key = _validate_key(key, channel, trust)
    snapshot = _validate_snapshot_id(snapshot)
    if not isinstance(sequence, int) or isinstance(sequence, bool) or sequence <= 0:
        raise SequenceError("promotion sequence must be a positive integer")
    snap_info = _verify_snapshot(store, snapshot, trust, policy)
    release_doc = snap_info["release"]
    release_sha = snap_info["release_sha256"]

    result: dict[str, Any] = {
        "snapshot": snapshot,
        "channel": channel,
        "sequence": sequence,
        "release_sha256": release_sha,
        "release": release_doc,
        "targets": {},
        "currents": {},
        "packages": sorted(
            rec["name"]
            for profile in snap_info["targets"]
            for rec in snap_info["targets"][profile]["records"]
        ),
    }

    with _store_lock(store):
        planned: list[tuple[Path, bytes, dict[str, Any]]] = []
        for profile in sorted(release_doc["targets"]):
            entry = release_doc["targets"][profile]
            arch, platform, abi = entry["arch"], entry["platform"], entry["abi"]
            current_path = _current_path(store, channel, arch, platform, abi)
            payload = {
                "format": 2,
                "channel": channel,
                "arch": arch,
                "platform": platform,
                "abi": abi,
                "sequence": sequence,
                "snapshot": snapshot,
                "release_sha256": release_sha,
            }
            write_bytes: bytes | None = signing.make_channel_current(payload, signing_key)
            if current_path.exists():
                parsed = _verify_current_bytes(
                    current_path.read_bytes(), current_path, trust, channel, (arch, platform, abi)
                )
                existing = parsed["payload"]
                if sequence < existing["sequence"]:
                    raise SequenceError(
                        f"channel {channel} target {profile}: sequence rollback "
                        f"{sequence} < {existing['sequence']}"
                    )
                if sequence == existing["sequence"]:
                    if (
                        existing["snapshot"] == snapshot
                        and existing["release_sha256"] == release_sha
                    ):
                        write_bytes = None
                    else:
                        raise SequenceError(
                            f"channel {channel} target {profile}: sequence {sequence} already "
                            "used with a different payload"
                        )
            planned.append((current_path, write_bytes, payload) if write_bytes is not None
                           else (current_path, None, payload))
            result["currents"][profile] = payload

        for path, write_bytes, _payload in planned:
            if write_bytes is not None:
                _atomic_write(path, write_bytes)

    if len(result["currents"]) == 1:
        profile = next(iter(result["currents"]))
        target_info = snap_info["targets"][profile]
        result["current"] = result["currents"][profile]
        result["records"] = target_info["records"]
        result["index_meta"] = target_info["meta"]
        result["index_sha256"] = target_info["index_sha256"]
        result["target"] = snap_info["release"]["targets"][profile]
    return result


# ── lock update ────────────────────────────────────────────────────────────

def update_lock(
    store: str | os.PathLike[str],
    lock_path: str | os.PathLike[str],
    snapshot: str,
    channel: str,
    targets: list[str] | None,
    trust_keys: list[dict[str, str]],
    policy: dict[str, Any],
) -> dict[str, Any]:
    store = Path(store)
    lock_path = Path(lock_path)
    policy = _validate_policy(policy)
    trust = _validate_trust(trust_keys)
    if channel not in signing.CHANNELS:
        raise PolicyError(f"official channel must be testing or stable, got {channel!r}")
    snapshot = _validate_snapshot_id(snapshot)
    lock = plan_mod.load_lock(lock_path)
    lock_targets = lock["targets"]
    if targets is None:
        selected = sorted(lock_targets)
    else:
        if not isinstance(targets, list) or not targets:
            raise ReleaseError("update_lock targets must be a non-empty list")
        selected = sorted(set(targets))
        for target in selected:
            if target not in lock_targets:
                raise VerifyError(f"lock does not contain target {target!r}")

    updates: dict[str, dict[str, Any]] = {}
    report: dict[str, Any] = {"snapshot": snapshot, "channel": channel, "targets": {}}
    for profile in selected:
        info = verify_channel(store, profile, channel, trust, policy)
        if info["current"]["snapshot"] != snapshot:
            raise VerifyError(
                f"channel {channel} target {profile} points to snapshot "
                f"{info['current']['snapshot']!r}, not requested {snapshot!r}"
            )
        entry = lock_targets[profile]
        for key_name in ("arch", "platform", "abi"):
            if entry[key_name] != info["current"][key_name]:
                raise VerifyError(
                    f"target {profile}: lock {key_name} {entry[key_name]!r} does not match "
                    f"channel pointer {info['current'][key_name]!r}"
                )
        new_sequence = info["current"]["sequence"]
        old_channel = entry.get("channel")
        old_sequence = entry.get("channel_sequence")
        if old_channel == channel and isinstance(old_sequence, int) and not isinstance(old_sequence, bool):
            if new_sequence < old_sequence:
                raise SequenceError(
                    f"target {profile}: lock sequence rollback {new_sequence} < {old_sequence}"
                )
            if new_sequence == old_sequence and (
                entry.get("snapshot") != snapshot
                or entry.get("release_sha256") != info["release_sha256"]
            ):
                raise SequenceError(
                    f"target {profile}: lock sequence {new_sequence} already used with different payload"
                )
        updated = dict(entry)
        updated["snapshot"] = snapshot
        updated["channel"] = channel
        updated["channel_sequence"] = new_sequence
        updated["release_sha256"] = info["release_sha256"]
        updated["index_sha256"] = info["index_sha256"]
        updates[profile] = updated
        report["targets"][profile] = {
            "snapshot": snapshot,
            "channel": channel,
            "sequence": new_sequence,
            "release_sha256": info["release_sha256"],
            "index_sha256": info["index_sha256"],
        }

    new_lock = dict(lock)
    new_targets = dict(lock_targets)
    for profile, updated in updates.items():
        new_targets[profile] = updated
    new_lock["targets"] = new_targets
    plan_mod.validate_lock(new_lock)
    payload = (json.dumps(new_lock, indent=2, sort_keys=True) + "\n").encode("utf-8")
    _atomic_write(lock_path, payload)
    report["lock"] = str(lock_path)
    return report


# ── garbage collection ─────────────────────────────────────────────────────

def _snapshot_referenced_objects(store: Path, snapshot: str) -> set[str]:
    digests: set[str] = set()
    snap_dir = store / "snapshots" / snapshot
    if not snap_dir.is_dir():
        return digests
    for index_path in sorted(snap_dir.glob("*/*/*/INDEX.v2")):
        try:
            _meta, records = v2.parse_index_v2(index_path.read_bytes())
        except (OSError, v2.V2Error) as exc:
            raise VerifyError(f"cannot parse snapshot index {index_path}: {exc}") from exc
        for rec in records:
            digests.add(rec["sha256"])
    return digests


def gc(
    store: str | os.PathLike[str],
    policy: dict[str, Any],
    lock_paths: list[str | os.PathLike[str]] | None = None,
    now: datetime | str | None = None,
) -> dict[str, Any]:
    store = Path(store)
    policy = _validate_policy(policy)
    if now is None:
        now_dt = datetime.now(timezone.utc)
    elif isinstance(now, datetime):
        if now.tzinfo is None:
            now_dt = now.replace(tzinfo=timezone.utc)
        else:
            now_dt = now.astimezone(timezone.utc)
    elif isinstance(now, str):
        now_dt = _parse_iso_datetime(now, "gc now")
    else:
        raise ReleaseError("gc now must be a datetime or ISO timestamp")
    support_window = timedelta(days=int(policy["support_days"]))

    snapshots_dir = store / "snapshots"
    snapshot_ids = (
        sorted(p.name for p in snapshots_dir.iterdir() if p.is_dir() and not p.name.startswith("."))
        if snapshots_dir.is_dir()
        else []
    )
    protected: set[str] = set()
    reasons: dict[str, list[str]] = {sid: [] for sid in snapshot_ids}

    def protect(snapshot_id: str | None, reason: str) -> None:
        if isinstance(snapshot_id, str) and snapshot_id in reasons:
            protected.add(snapshot_id)
            reasons[snapshot_id].append(reason)

    # Channel pointers (all channels, even malformed ones are conservatively skipped).
    channels_dir = store / "channels"
    if channels_dir.is_dir():
        for path in sorted(channels_dir.glob("*/*/*/*/current")):
            try:
                parsed = signing.parse_channel_current(path.read_bytes())
            except (OSError, signing.SigningError):
                continue
            protect(parsed["payload"]["snapshot"], f"channel:{path.relative_to(store)}")

    # Active locks reference snapshots.
    for lock_path in lock_paths or []:
        try:
            lock_doc = json.loads(Path(lock_path).read_text(encoding="utf-8"))
        except (OSError, ValueError) as exc:
            raise ReleaseError(f"cannot read active lock {lock_path}: {exc}") from exc
        targets = lock_doc.get("targets") if isinstance(lock_doc, dict) else None
        if isinstance(targets, dict):
            for entry in targets.values():
                if isinstance(entry, dict):
                    protect(entry.get("snapshot"), f"lock:{lock_path}")

    # Active leases protect their pinned snapshots; expired leases do not.
    leases_dir = store / "leases"
    if leases_dir.is_dir():
        for path in sorted(leases_dir.glob("*.json")):
            try:
                lease = json.loads(path.read_text(encoding="utf-8"))
            except (OSError, ValueError):
                continue
            if not isinstance(lease, dict):
                continue
            snapshot_id = lease.get("snapshot")
            expires = lease.get("expires_at")
            try:
                expires_dt = _parse_iso_datetime(expires, f"lease {path.name}")
            except ReleaseError:
                protect(snapshot_id, f"lease-unparsed:{path.name}")
                continue
            if expires_dt > now_dt:
                protect(snapshot_id, f"lease:{lease.get('lease_id', path.name)}")

    for snapshot_id in snapshot_ids:
        snap_dir = snapshots_dir / snapshot_id
        if (snap_dir / "retain").exists():
            protect(snapshot_id, "retain-marker")
        release_path = snap_dir / "release.json"
        try:
            doc = json.loads(release_path.read_text(encoding="utf-8"))
            created = _parse_iso_datetime(doc.get("created_at"), "snapshot created_at")
        except (OSError, ValueError, ReleaseError):
            protect(snapshot_id, "created-at-unreadable")
            continue
        if now_dt - created <= support_window:
            protect(snapshot_id, "support-window")

    removed_snapshots = sorted(sid for sid in snapshot_ids if sid not in protected)
    for snapshot_id in removed_snapshots:
        shutil.rmtree(snapshots_dir / snapshot_id)

    referenced: set[str] = set()
    for snapshot_id in snapshot_ids:
        if snapshot_id in removed_snapshots:
            continue
        referenced.update(_snapshot_referenced_objects(store, snapshot_id))

    removed_objects: list[str] = []
    objects_dir = store / "objects" / "sha256"
    if objects_dir.is_dir():
        for path in sorted(objects_dir.iterdir()):
            if not path.is_file():
                continue
            if not SHA_RE.fullmatch(path.name):
                continue
            if path.name in referenced:
                continue
            path.unlink()
            removed_objects.append(path.name)
    return {
        "removed_snapshots": removed_snapshots,
        "removed_objects": sorted(removed_objects),
        "protected_snapshots": sorted(protected),
    }


# ── CLI ────────────────────────────────────────────────────────────────────

def _load_json(path: str | os.PathLike[str], what: str) -> Any:
    try:
        return json.loads(Path(path).read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        raise ReleaseError(f"cannot read {what} {path}: {exc}") from exc


def _parse_target_repos(values: list[str]) -> dict[str, str]:
    result: dict[str, str] = {}
    for value in values:
        if "=" not in value:
            raise ReleaseError(f"--target must be PROFILE=REPO, got {value!r}")
        profile, path = value.split("=", 1)
        if not profile or not path:
            raise ReleaseError(f"--target must be PROFILE=REPO, got {value!r}")
        if profile in result:
            raise ReleaseError(f"duplicate --target for profile {profile!r}")
        result[profile] = path
    return result


def _cmd_publish(args: argparse.Namespace) -> dict[str, Any]:
    lock = _load_json(args.lock, "lock")
    policy = _load_json(args.policy, "policy")
    trust = signing.load_trust(args.trust)
    key = signing.load_private_key(args.key_file)
    manifests = [
        _load_json(path, "candidate manifest") for path in (args.candidate_manifest or [])
    ]
    return publish(
        store=args.store,
        lock=lock,
        target_repos=_parse_target_repos(args.target),
        snapshot=args.snapshot,
        sequence=args.sequence,
        channel=args.channel,
        key=key,
        trust_keys=trust,
        policy=policy,
        candidate_manifests=manifests or None,
        created_at=args.created_at,
    )


def _cmd_verify(args: argparse.Namespace) -> dict[str, Any]:
    info = verify_channel(
        store=args.store,
        target=args.target,
        channel=args.channel,
        trust_keys=signing.load_trust(args.trust),
        policy=_load_json(args.policy, "policy"),
    )
    return {
        "snapshot": info["snapshot"],
        "release_sha256": info["release_sha256"],
        "current": info["current"],
        "packages": sorted(rec["name"] for rec in info["records"]),
    }


def _cmd_promote(args: argparse.Namespace) -> dict[str, Any]:
    return promote(
        store=args.store,
        snapshot=args.snapshot,
        sequence=args.sequence,
        channel=args.channel,
        key=signing.load_private_key(args.key_file),
        trust_keys=signing.load_trust(args.trust),
        policy=_load_json(args.policy, "policy"),
    )


def _cmd_update_lock(args: argparse.Namespace) -> dict[str, Any]:
    return update_lock(
        store=args.store,
        lock_path=args.lock,
        snapshot=args.snapshot,
        channel=args.channel,
        targets=args.target or None,
        trust_keys=signing.load_trust(args.trust),
        policy=_load_json(args.policy, "policy"),
    )


def _cmd_gc(args: argparse.Namespace) -> dict[str, Any]:
    return gc(
        store=args.store,
        policy=_load_json(args.policy, "policy"),
        lock_paths=args.lock or [],
        now=args.now,
    )


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="ospkg v2 release pipeline")
    sub = parser.add_subparsers(dest="command", required=True)

    p_pub = sub.add_parser("publish", help="publish a signed snapshot and update channel")
    p_pub.add_argument("--store", required=True, type=Path)
    p_pub.add_argument("--lock", required=True, type=Path)
    p_pub.add_argument("--policy", required=True, type=Path)
    p_pub.add_argument("--trust", required=True, type=Path)
    p_pub.add_argument("--key-file", required=True, type=Path)
    p_pub.add_argument("--channel", required=True)
    p_pub.add_argument("--sequence", required=True, type=int)
    p_pub.add_argument("--snapshot", required=True)
    p_pub.add_argument("--created-at", default=None)
    p_pub.add_argument("--target", action="append", required=True)
    p_pub.add_argument("--candidate-manifest", action="append", default=[])

    p_ver = sub.add_parser("verify", help="verify a signed channel pointer")
    p_ver.add_argument("--store", required=True, type=Path)
    p_ver.add_argument("--policy", required=True, type=Path)
    p_ver.add_argument("--trust", required=True, type=Path)
    p_ver.add_argument("--target", required=True)
    p_ver.add_argument("--channel", required=True)

    p_prom = sub.add_parser("promote", help="promote an existing snapshot to a channel")
    p_prom.add_argument("--store", required=True, type=Path)
    p_prom.add_argument("--policy", required=True, type=Path)
    p_prom.add_argument("--trust", required=True, type=Path)
    p_prom.add_argument("--key-file", required=True, type=Path)
    p_prom.add_argument("--snapshot", required=True)
    p_prom.add_argument("--sequence", required=True, type=int)
    p_prom.add_argument("--channel", required=True)

    p_lock = sub.add_parser("update-lock", help="explicitly update lock channel tracking")
    p_lock.add_argument("--store", required=True, type=Path)
    p_lock.add_argument("--lock", required=True, type=Path)
    p_lock.add_argument("--snapshot", required=True)
    p_lock.add_argument("--channel", required=True)
    p_lock.add_argument("--policy", required=True, type=Path)
    p_lock.add_argument("--trust", required=True, type=Path)
    p_lock.add_argument("--target", action="append", default=[])

    p_gc = sub.add_parser("gc", help="garbage collect unreferenced snapshots/objects")
    p_gc.add_argument("--store", required=True, type=Path)
    p_gc.add_argument("--policy", required=True, type=Path)
    p_gc.add_argument("--lock", action="append", default=[])
    p_gc.add_argument("--now", default=None)

    args = parser.parse_args(argv)
    handlers = {
        "publish": _cmd_publish,
        "verify": _cmd_verify,
        "promote": _cmd_promote,
        "update-lock": _cmd_update_lock,
        "gc": _cmd_gc,
    }
    try:
        result = handlers[args.command](args)
    except (ReleaseError, plan_mod.PlanError, signing.SigningError, OSError, ValueError) as exc:
        print(f"release: ERROR: {exc}", file=sys.stderr)
        return 1
    print(json.dumps(result, indent=2, sort_keys=True))
    return 0


if __name__ == "__main__":
    sys.exit(main())
