#!/usr/bin/env python3
"""Google Cloud Storage sync and anonymous public verification for ospkg v2.

The release store layout is produced by tools/pkg/release.py.  This helper
keeps the local filesystem release pipeline unchanged and adds an explicitly
ordered GCS publication step:

  1. read existing signed channel pointers from the public base URL so
     release.py validates sequence rollback against the real remote state;
  2. upload immutable objects, snapshots and identity bindings with
     ifGenerationMatch=0 (create-only; existing content must match);
  3. replace signed channel pointers last with ifGenerationMatch set to the
     generation observed just before the write (0 for a new pointer);
  4. verify the published store anonymously through the public base URL by
     downloading the full snapshot graph and running the production verifier.

No third-party client library is required: authentication is a short-lived
OAuth bearer token supplied in GCS_ACCESS_TOKEN (normally produced by
google-github-actions/auth via Workload Identity Federation).
"""

from __future__ import annotations

import argparse
import base64
import hashlib
import json
import os
import re
import sys
import tempfile
import urllib.error
import urllib.parse
import urllib.request
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.pkg import plan as plan_mod  # noqa: E402
from tools.pkg import release, signing, v2  # noqa: E402
from tools.pkg._common import sha256_bytes as _sha256_bytes  # noqa: E402

SHA_RE = re.compile(r"^[0-9a-f]{64}$")
IDENTITY_HASH_RE = re.compile(r"^[0-9a-f]{64}\\.json$")
DEFAULT_TIMEOUT = 300.0


class GcsStoreError(RuntimeError):
    pass


class GcsPreconditionError(GcsStoreError):
    pass


class GcsConflictError(GcsStoreError):
    pass


def _write_local(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


@dataclass(frozen=True)
class StoreTarget:
    base_url: str
    bucket: str
    api_root: str

    def public_url(self, name: str) -> str:
        return self.base_url.rstrip("/") + "/" + urllib.parse.quote(name, safe="/")

    def metadata_url(self, name: str) -> str:
        bucket = urllib.parse.quote(self.bucket, safe="")
        object_name = urllib.parse.quote(name, safe="")
        return f"{self.api_root.rstrip('/')}/storage/v1/b/{bucket}/o/{object_name}"

    def upload_url(self, name: str, if_generation_match: str) -> str:
        bucket = urllib.parse.quote(self.bucket, safe="")
        query = urllib.parse.urlencode(
            {
                "uploadType": "media",
                "name": name,
                "ifGenerationMatch": str(if_generation_match),
            }
        )
        return f"{self.api_root.rstrip('/')}/upload/storage/v1/b/{bucket}/o?{query}"


def resolve_store_target(
    policy: dict[str, Any],
    *,
    base_url: str | None = None,
    bucket: str | None = None,
    api_root: str | None = None,
) -> StoreTarget:
    policy = release._validate_policy(policy)
    url = base_url or policy["store"]["url"]
    parsed = urllib.parse.urlsplit(url)
    if parsed.scheme not in ("http", "https") or not parsed.netloc:
        raise GcsStoreError(f"invalid store base URL: {url!r}")
    if bucket is None:
        if parsed.netloc != "storage.googleapis.com":
            raise GcsStoreError(
                "store bucket must be supplied for a non storage.googleapis.com URL"
            )
        path = parsed.path.strip("/")
        parts = path.split("/") if path else []
        if not parts or not parts[0]:
            raise GcsStoreError(f"cannot derive bucket from store URL {url!r}")
        if len(parts) > 1:
            raise GcsStoreError(
                f"store URL {url!r} must point at the bucket root for ospkg layout"
            )
        bucket = parts[0]
    if not bucket or "/" in bucket:
        raise GcsStoreError(f"invalid bucket name {bucket!r}")
    root = api_root or f"{parsed.scheme}://{parsed.netloc}"
    return StoreTarget(base_url=url.rstrip("/"), bucket=bucket, api_root=root.rstrip("/"))


def _http_request(
    method: str,
    url: str,
    *,
    data: bytes | None = None,
    headers: dict[str, str] | None = None,
    timeout: float = DEFAULT_TIMEOUT,
) -> tuple[int, dict[str, str], bytes]:
    request = urllib.request.Request(
        url, data=data, method=method, headers=dict(headers or {})
    )
    try:
        with urllib.request.urlopen(request, timeout=timeout) as response:
            return response.getcode(), dict(response.headers.items()), response.read()
    except urllib.error.HTTPError as exc:
        try:
            body = exc.read() if exc.fp is not None else b""
        finally:
            try:
                exc.close()
            except OSError:
                pass
        return exc.code, dict(exc.headers.items()) if exc.headers else {}, body
    except (urllib.error.URLError, TimeoutError, OSError) as exc:
        raise GcsStoreError(f"{method} {url} failed: {exc}") from exc


class GcsClient:
    def __init__(self, target: StoreTarget, token: str | None = None) -> None:
        self.target = target
        self.token = token

    def _require_token(self) -> str:
        if not self.token:
            raise GcsStoreError(
                "GCS_ACCESS_TOKEN is required for authenticated push operations"
            )
        return self.token

    def public_get(self, name: str, *, missing_ok: bool = False) -> bytes | None:
        url = self.target.public_url(name)
        headers: dict[str, str] = {}
        if name.startswith("channels/"):
            import time

            sep = "&" if "?" in url else "?"
            url = f"{url}{sep}t={time.time_ns()}"
            headers["Cache-Control"] = "no-cache"
        status, _headers, body = _http_request("GET", url, headers=headers)
        if status == 404 and missing_ok:
            return None
        if status != 200:
            preview = body[:200].decode("utf-8", errors="replace")
            raise GcsStoreError(f"public GET {name}: HTTP {status}: {preview!r}")
        return body

    def get_generation(self, name: str) -> tuple[str | None, dict[str, Any] | None]:
        status, _headers, body = _http_request(
            "GET",
            self.target.metadata_url(name),
            headers={"Authorization": f"Bearer {self._require_token()}"},
        )
        if status == 404:
            return None, None
        if status != 200:
            preview = body[:200].decode("utf-8", errors="replace")
            raise GcsStoreError(f"metadata GET {name}: HTTP {status}: {preview!r}")
        try:
            doc = json.loads(body.decode("utf-8"))
        except (UnicodeDecodeError, ValueError) as exc:
            raise GcsStoreError(f"metadata GET {name}: invalid JSON: {exc}") from exc
        generation = doc.get("generation") if isinstance(doc, dict) else None
        if not isinstance(generation, str) or not generation:
            raise GcsStoreError(f"metadata GET {name}: missing generation")
        return generation, doc

    def api_download(self, name: str) -> bytes | None:
        url = self.target.metadata_url(name) + "?alt=media"
        status, _headers, body = _http_request(
            "GET", url, headers={"Authorization": f"Bearer {self._require_token()}"}
        )
        if status == 404:
            return None
        if status != 200:
            preview = body[:200].decode("utf-8", errors="replace")
            raise GcsStoreError(f"authenticated GET {name}: HTTP {status}: {preview!r}")
        return body

    def _upload(self, name: str, data: bytes, generation: str) -> dict[str, Any] | None:
        url = self.target.upload_url(name, generation)
        status, _headers, body = _http_request(
            "POST",
            url,
            data=data,
            headers={
                "Authorization": f"Bearer {self._require_token()}",
                "Content-Type": "application/octet-stream",
            },
        )
        if status in (200, 201):
            try:
                doc = json.loads(body.decode("utf-8"))
            except (UnicodeDecodeError, ValueError) as exc:
                raise GcsStoreError(f"upload {name}: invalid response JSON: {exc}") from exc
            if isinstance(doc, dict) and doc.get("name") not in (None, name):
                raise GcsStoreError(
                    f"upload {name}: response name {doc.get('name')!r} mismatch"
                )
            return doc if isinstance(doc, dict) else {}
        if status == 412:
            return None
        preview = body[:200].decode("utf-8", errors="replace")
        raise GcsStoreError(f"upload {name}: HTTP {status}: {preview!r}")

    def upload_create_only(self, name: str, data: bytes) -> dict[str, Any] | None:
        return self._upload(name, data, "0")

    def set_cache_control(self, name: str, cache_control: str) -> None:
        payload = json.dumps({"cacheControl": cache_control}).encode("utf-8")
        status, _headers, body = _http_request(
            "PATCH",
            self.target.metadata_url(name),
            data=payload,
            headers={
                "Authorization": f"Bearer {self._require_token()}",
                "Content-Type": "application/json",
            },
        )
        if status not in (200, 201):
            preview = body[:200].decode("utf-8", errors="replace")
            raise GcsStoreError(f"metadata PATCH {name}: HTTP {status}: {preview!r}")

    def upload_replace(self, name: str, data: bytes, generation: str) -> dict[str, Any]:
        doc = self._upload(name, data, str(generation))
        if doc is None:
            raise GcsPreconditionError(
                f"precondition failed updating {name} (expected generation {generation})"
            )
        if name.startswith("channels/"):
            self.set_cache_control(name, "no-cache, max-age=0")
        return doc


def _load_policy_and_trust(policy_path: Path, trust_path: Path) -> tuple[dict[str, Any], list[dict[str, str]]]:
    try:
        policy = json.loads(policy_path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        raise GcsStoreError(f"cannot read policy {policy_path}: {exc}") from exc
    try:
        trust = signing.load_trust(trust_path)
    except signing.SigningError as exc:
        raise GcsStoreError(f"cannot load trust root {trust_path}: {exc}") from exc
    release._validate_policy(policy)
    return policy, trust


def _lock_targets(lock_path: Path) -> dict[str, dict[str, Any]]:
    try:
        lock = plan_mod.load_lock(lock_path)
    except (OSError, ValueError, plan_mod.PlanError) as exc:
        raise GcsStoreError(f"cannot load lock {lock_path}: {exc}") from exc
    return lock["targets"]


def _geometry(target_entry: dict[str, Any]) -> tuple[str, str, str]:
    values = (target_entry.get("arch"), target_entry.get("platform"), target_entry.get("abi"))
    if any(not isinstance(v, str) or not v or "/" in v for v in values):
        raise GcsStoreError(f"invalid lock target geometry: {values!r}")
    return values  # type: ignore[return-value]


def _channel_rel(channel: str, arch: str, platform: str, abi: str) -> str:
    return f"channels/{channel}/{arch}/{platform}/{abi}/current"


def _verify_pointer(
    data: bytes,
    *,
    what: str,
    trust_keys: list[dict[str, str]],
    channel: str,
    geometry: tuple[str, str, str],
) -> dict[str, Any]:
    try:
        parsed = signing.verify_channel_current(
            data, trust_keys, expected_channel=channel
        )
    except signing.SigningError as exc:
        raise GcsStoreError(f"{what}: invalid channel pointer: {exc}") from exc
    payload = parsed["payload"]
    actual = (payload["arch"], payload["platform"], payload["abi"])
    if actual != geometry:
        raise GcsStoreError(
            f"{what}: target mismatch payload={actual} expected={geometry}"
        )
    return parsed


def _hydrate_public_snapshot(
    client: GcsClient,
    dest_store: Path,
    snapshot: str,
    trust_keys: list[dict[str, str]],
    *,
    include_objects: bool = True,
) -> dict[str, Any]:
    release_name = f"snapshots/{snapshot}/release.json"
    sig_name = f"snapshots/{snapshot}/release.sig"
    release_bytes = client.public_get(release_name)
    sig_bytes = client.public_get(sig_name)
    assert release_bytes is not None and sig_bytes is not None
    try:
        signing.verify_release_signature(sig_bytes, release_bytes, trust_keys)
    except signing.SigningError as exc:
        raise GcsStoreError(f"{release_name}: invalid release signature: {exc}") from exc
    try:
        doc = release._parse_release_doc(release_bytes, release.VerifyError)
    except release.VerifyError as exc:
        raise GcsStoreError(str(exc)) from exc
    if doc["snapshot"] != snapshot:
        raise GcsStoreError(
            f"{release_name}: snapshot {doc['snapshot']!r} != {snapshot!r}"
        )
    _write_local(dest_store / release_name, release_bytes)
    _write_local(dest_store / sig_name, sig_bytes)

    pending_objects: dict[str, str] = {}
    pending_identities: dict[str, Path] = {}
    packages_by_target: dict[str, list[str]] = {}
    for profile, entry in sorted(doc["targets"].items()):
        index_name = f"snapshots/{snapshot}/{entry['index']}"
        index_bytes = client.public_get(index_name)
        assert index_bytes is not None
        if _sha256_bytes(index_bytes) != entry["index_sha256"]:
            raise GcsStoreError(f"{index_name}: INDEX.v2 digest mismatch")
        _write_local(dest_store / index_name, index_bytes)
        try:
            _meta, records = v2.parse_index_v2(index_bytes)
        except v2.FormatError:
            # Transition guard: skip legacy published rows whose version string
            # predates strict MAJOR.MINOR.PATCH[-rcN] validation (e.g. 2026-12-03).
            filtered: list[bytes] = []
            skipped = 0
            for raw in index_bytes.splitlines():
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
                raise GcsStoreError(f"{index_name}: invalid INDEX.v2")
            try:
                _meta, records = v2.parse_index_v2(b"\n".join(filtered) + b"\n")
            except v2.V2Error as exc:
                raise GcsStoreError(f"{index_name}: invalid INDEX.v2: {exc}") from exc
        except v2.V2Error as exc:
            raise GcsStoreError(f"{index_name}: invalid INDEX.v2: {exc}") from exc
        packages_by_target[profile] = sorted(rec["name"] for rec in records)
        if not include_objects:
            continue
        for rec in records:
            digest = rec["sha256"]
            object_name = f"objects/sha256/{digest}"
            local_obj = dest_store / object_name
            if digest not in pending_objects:
                if local_obj.is_file() and _sha256_bytes(local_obj.read_bytes()) == digest:
                    pass
                else:
                    pending_objects[digest] = object_name
            identity_path = release.identity_record_path(dest_store, rec)
            identity_name = identity_path.relative_to(dest_store).as_posix()
            if identity_name not in pending_identities and not identity_path.is_file():
                pending_identities[identity_name] = identity_path

    def _fetch_object(item: tuple[str, str]) -> None:
        digest, object_name = item
        data = client.public_get(object_name)
        assert data is not None
        if _sha256_bytes(data) != digest:
            raise GcsStoreError(f"{object_name}: object digest mismatch")
        _write_local(dest_store / object_name, data)

    def _fetch_identity(item: tuple[str, Path]) -> None:
        identity_name, identity_path = item
        data = client.public_get(identity_name)
        assert data is not None
        _write_local(identity_path, data)

    if pending_objects or pending_identities:
        with ThreadPoolExecutor(max_workers=8) as pool:
            obj_futs = [pool.submit(_fetch_object, item) for item in sorted(pending_objects.items())]
            id_futs = [pool.submit(_fetch_identity, item) for item in sorted(pending_identities.items())]
            for fut in obj_futs + id_futs:
                fut.result()

    return {
        "snapshot": doc["snapshot"],
        "release_sha256": _sha256_bytes(release_bytes),
        "packages_by_target": packages_by_target,
    }


def fetch_channels(
    *,
    store: str | os.PathLike[str],
    lock_path: str | os.PathLike[str],
    policy: dict[str, Any],
    trust_keys: list[dict[str, str]],
    channels: list[str],
    base_url: str | None = None,
    bucket: str | None = None,
    api_root: str | None = None,
    pointer_only: bool = False,
) -> dict[str, Any]:
    store_path = Path(store)
    target = resolve_store_target(
        policy, base_url=base_url, bucket=bucket, api_root=api_root
    )
    client = GcsClient(target)
    lock_targets = _lock_targets(Path(lock_path))
    result: dict[str, Any] = {"base_url": target.base_url, "channels": {}}
    hydrated_snapshots: set[str] = set()
    for channel in channels:
        if channel not in signing.CHANNELS:
            raise GcsStoreError(f"invalid channel {channel!r}")
        channel_result: dict[str, Any] = {}
        for profile in sorted(lock_targets):
            entry = lock_targets[profile]
            geometry = _geometry(entry)
            arch, platform, abi = geometry
            rel = _channel_rel(channel, arch, platform, abi)
            data = client.public_get(rel, missing_ok=True)
            local_path = store_path / rel
            if data is None:
                channel_result[profile] = None
                continue
            parsed = _verify_pointer(
                data,
                what=f"{channel}/{profile} public channel pointer",
                trust_keys=trust_keys,
                channel=channel,
                geometry=geometry,
            )
            payload = parsed["payload"]
            snapshot = payload["snapshot"]
            if snapshot not in hydrated_snapshots:
                _hydrate_public_snapshot(
                    client,
                    store_path,
                    snapshot,
                    trust_keys,
                    include_objects=not pointer_only,
                )
                hydrated_snapshots.add(snapshot)
            release._atomic_write(local_path, data)
            channel_result[profile] = {
                "sequence": payload["sequence"],
                "snapshot": snapshot,
                "release_sha256": payload["release_sha256"],
            }
        result["channels"][channel] = channel_result
    return result


def _identity_semantics(data: bytes, what: str) -> dict[str, Any]:
    try:
        doc = json.loads(data.decode("utf-8"))
    except (UnicodeDecodeError, ValueError) as exc:
        raise GcsStoreError(f"{what}: invalid identity JSON: {exc}") from exc
    if not isinstance(doc, dict) or doc.get("format") != 1:
        raise GcsStoreError(f"{what}: identity record must be format 1")
    identity = doc.get("identity")
    if not isinstance(identity, dict):
        raise GcsStoreError(f"{what}: identity record missing identity object")
    for key in ("sha256", "manifest_sha256"):
        value = doc.get(key)
        if not isinstance(value, str) or not SHA_RE.fullmatch(value):
            raise GcsStoreError(f"{what}: identity record invalid {key}")
    size = doc.get("size")
    if not isinstance(size, int) or isinstance(size, bool) or size < 0:
        raise GcsStoreError(f"{what}: identity record invalid size")
    return {
        "format": 1,
        "identity": identity,
        "sha256": doc["sha256"],
        "manifest_sha256": doc["manifest_sha256"],
        "size": size,
    }


def _snapshot_reference_records(
    store: Path,
    snapshots: set[str],
    trust_keys: list[dict[str, str]],
    policy: dict[str, Any],
) -> list[dict[str, Any]]:
    records: list[dict[str, Any]] = []
    for snapshot in sorted(snapshots):
        try:
            info = release._verify_snapshot(store, snapshot, trust_keys, policy)
        except release.ReleaseError as exc:
            raise GcsStoreError(f"local snapshot {snapshot}: {exc}") from exc
        for profile in sorted(info["targets"]):
            records.extend(info["targets"][profile]["records"])
    return records


def push(
    *,
    store: str | os.PathLike[str],
    lock_path: str | os.PathLike[str],
    policy: dict[str, Any],
    trust_keys: list[dict[str, str]],
    channel: str,
    token: str | None = None,
    base_url: str | None = None,
    bucket: str | None = None,
    api_root: str | None = None,
) -> dict[str, Any]:
    if channel not in signing.CHANNELS:
        raise GcsStoreError(f"invalid channel {channel!r}")
    store_path = Path(store)
    target = resolve_store_target(
        policy, base_url=base_url, bucket=bucket, api_root=api_root
    )
    client = GcsClient(target, token=token or os.environ.get("GCS_ACCESS_TOKEN"))
    lock_targets = _lock_targets(Path(lock_path))

    pointer_info: dict[str, dict[str, Any]] = {}
    snapshots: set[str] = set()
    for profile in sorted(lock_targets):
        geometry = _geometry(lock_targets[profile])
        try:
            info = release.verify_channel(
                store_path, profile, channel, trust_keys, policy
            )
        except release.ReleaseError as exc:
            raise GcsStoreError(
                f"local channel {channel} target {profile} failed verification: {exc}"
            ) from exc
        payload = info["current"]
        actual = (payload["arch"], payload["platform"], payload["abi"])
        if actual != geometry:
            raise GcsStoreError(
                f"local channel {channel} target {profile}: geometry {actual} != {geometry}"
            )
        rel = _channel_rel(channel, *geometry)
        local_path = store_path / rel
        if not local_path.is_file():
            raise GcsStoreError(f"local channel pointer missing: {local_path}")
        snapshots.add(info["snapshot"])
        pointer_info[profile] = {
            "rel": rel,
            "local_bytes": local_path.read_bytes(),
            "payload": payload,
            "geometry": geometry,
        }

    records = _snapshot_reference_records(store_path, snapshots, trust_keys, policy)
    object_digests = sorted({rec["sha256"] for rec in records})
    identity_paths = sorted(
        {
            release.identity_record_path(store_path, rec).relative_to(store_path).as_posix()
            for rec in records
        }
    )

    summary: dict[str, Any] = {
        "base_url": target.base_url,
        "channel": channel,
        "objects_uploaded": 0,
        "objects_existing": 0,
        "snapshots_uploaded": 0,
        "snapshot_files_existing": 0,
        "identities_uploaded": 0,
        "identities_existing": 0,
        "pointers_updated": {},
        "pointers_unchanged": [],
    }

    # 1. Immutable package objects (parallel upload/existence checks).
    def _push_one_object(digest: str) -> str:
        if not SHA_RE.fullmatch(digest):
            raise GcsStoreError(f"invalid object digest {digest!r}")
        path = store_path / "objects" / "sha256" / digest
        if not path.is_file():
            raise GcsStoreError(f"missing local object {digest}")
        data = path.read_bytes()
        if _sha256_bytes(data) != digest:
            raise GcsStoreError(f"local object {digest} digest mismatch")
        name = f"objects/sha256/{digest}"
        uploaded = client.upload_create_only(name, data)
        if uploaded is not None:
            return "uploaded"
        _gen, meta = client.get_generation(name)
        local_md5 = base64.b64encode(hashlib.md5(data).digest()).decode("ascii")
        if (
            isinstance(meta, dict)
            and meta.get("md5Hash") == local_md5
            and str(meta.get("size", "")) == str(len(data))
        ):
            return "existing"
        remote = client.api_download(name)
        if remote is None:
            raise GcsStoreError(f"{name}: create precondition failed but object is absent")
        if _sha256_bytes(remote) != digest:
            raise GcsConflictError(f"{name}: remote immutable object content differs")
        return "existing"

    if object_digests:
        workers = min(8, len(object_digests))
        with ThreadPoolExecutor(max_workers=workers) as pool:
            for outcome in pool.map(_push_one_object, object_digests):
                if outcome == "uploaded":
                    summary["objects_uploaded"] += 1
                else:
                    summary["objects_existing"] += 1

    # 2. Immutable signed snapshots (release.json, release.sig and indexes).
    for snapshot in sorted(snapshots):
        snap_dir = store_path / "snapshots" / snapshot
        if not snap_dir.is_dir():
            raise GcsStoreError(f"missing local snapshot directory {snap_dir}")
        for path in sorted(snap_dir.rglob("*")):
            if path.is_symlink():
                raise GcsStoreError(f"refusing symlink in snapshot: {path}")
            if not path.is_file():
                continue
            name = path.relative_to(store_path).as_posix()
            data = path.read_bytes()
            uploaded = client.upload_create_only(name, data)
            if uploaded is not None:
                summary["snapshots_uploaded"] += 1
                continue
            remote = client.api_download(name)
            if remote is None:
                raise GcsStoreError(f"{name}: create precondition failed but file is absent")
            if remote != data:
                raise GcsConflictError(f"{name}: remote immutable snapshot content differs")
            summary["snapshot_files_existing"] += 1

    # 3. Identity content bindings (snapshot field may legitimately differ on
    # reuse of the same identity+content in a later snapshot).
    for identity_rel in identity_paths:
        path = store_path / identity_rel
        if not path.is_file():
            raise GcsStoreError(f"missing local identity record {path}")
        data = path.read_bytes()
        local_semantics = _identity_semantics(data, identity_rel)
        uploaded = client.upload_create_only(identity_rel, data)
        if uploaded is not None:
            summary["identities_uploaded"] += 1
            continue
        remote = client.api_download(identity_rel)
        if remote is None:
            raise GcsStoreError(
                f"{identity_rel}: create precondition failed but record is absent"
            )
        remote_semantics = _identity_semantics(remote, identity_rel)
        if remote_semantics != local_semantics:
            raise GcsConflictError(
                f"{identity_rel}: existing identity binding has different content"
            )
        summary["identities_existing"] += 1

    # 4. Conditionally replace signed channel pointers last.
    for profile in sorted(pointer_info):
        info = pointer_info[profile]
        rel = info["rel"]
        local_payload = info["payload"]
        generation, _doc = client.get_generation(rel)
        if generation is not None:
            remote_bytes = client.api_download(rel)
            if remote_bytes is None:
                raise GcsStoreError(f"{rel}: metadata present but download returned 404")
            remote_parsed = _verify_pointer(
                remote_bytes,
                what=f"remote channel pointer {rel}",
                trust_keys=trust_keys,
                channel=channel,
                geometry=info["geometry"],
            )
            remote_payload = remote_parsed["payload"]
            local_seq = local_payload["sequence"]
            remote_seq = remote_payload["sequence"]
            if local_seq < remote_seq:
                raise release.SequenceError(
                    f"channel {channel} target {profile}: sequence rollback "
                    f"{local_seq} < {remote_seq}"
                )
            if local_seq == remote_seq:
                if (
                    local_payload["snapshot"] == remote_payload["snapshot"]
                    and local_payload["release_sha256"] == remote_payload["release_sha256"]
                ):
                    summary["pointers_unchanged"].append(profile)
                    continue
                raise release.SequenceError(
                    f"channel {channel} target {profile}: sequence {local_seq} "
                    "already used with a different payload"
                )
            precondition = generation
        else:
            precondition = "0"
        uploaded = client.upload_replace(rel, info["local_bytes"], precondition)
        summary["pointers_updated"][profile] = {
            "sequence": local_payload["sequence"],
            "snapshot": local_payload["snapshot"],
            "release_sha256": local_payload["release_sha256"],
            "generation": uploaded.get("generation"),
        }
    return summary


def verify_public(
    *,
    lock_path: str | os.PathLike[str],
    policy: dict[str, Any],
    trust_keys: list[dict[str, str]],
    target_profile: str,
    channel: str,
    base_url: str | None = None,
    bucket: str | None = None,
    api_root: str | None = None,
    expect_snapshot: str | None = None,
    expect_sequence: int | None = None,
    expect_release_sha256: str | None = None,
    pointer_only: bool = False,
) -> dict[str, Any]:
    if channel not in signing.CHANNELS:
        raise GcsStoreError(f"invalid channel {channel!r}")
    lock_targets = _lock_targets(Path(lock_path))
    if target_profile not in lock_targets:
        raise GcsStoreError(f"lock does not contain target {target_profile!r}")
    geometry = _geometry(lock_targets[target_profile])
    target = resolve_store_target(
        policy, base_url=base_url, bucket=bucket, api_root=api_root
    )
    client = GcsClient(target)
    rel = _channel_rel(channel, *geometry)
    data = client.public_get(rel)
    assert data is not None
    parsed = _verify_pointer(
        data,
        what=f"public channel pointer {rel}",
        trust_keys=trust_keys,
        channel=channel,
        geometry=geometry,
    )
    payload = parsed["payload"]
    snapshot = payload["snapshot"]
    if expect_snapshot is not None and snapshot != expect_snapshot:
        raise GcsStoreError(
            f"published snapshot {snapshot!r} != expected {expect_snapshot!r}"
        )
    if expect_sequence is not None and payload["sequence"] != expect_sequence:
        raise GcsStoreError(
            f"published sequence {payload['sequence']} != expected {expect_sequence}"
        )
    if (
        expect_release_sha256 is not None
        and payload["release_sha256"] != expect_release_sha256
    ):
        raise GcsStoreError(
            f"published release_sha256 {payload['release_sha256']} "
            f"!= expected {expect_release_sha256}"
        )
    with tempfile.TemporaryDirectory(prefix="ospkg-gcs-verify-") as tmp:
        store_path = Path(tmp)
        _write_local(store_path / rel, data)
        hydrated = _hydrate_public_snapshot(
            client,
            store_path,
            snapshot,
            trust_keys,
            include_objects=not pointer_only,
        )
        if pointer_only:
            if hydrated["release_sha256"] != payload["release_sha256"]:
                raise GcsStoreError(
                    f"pointer release_sha256 {payload['release_sha256']} "
                    f"!= release.json {hydrated['release_sha256']}"
                )
            return {
                "snapshot": hydrated["snapshot"],
                "release_sha256": hydrated["release_sha256"],
                "current": payload,
                "packages": hydrated["packages_by_target"].get(target_profile, []),
            }
        try:
            info = release.verify_channel(
                store_path, target_profile, channel, trust_keys, policy
            )
        except release.ReleaseError as exc:
            raise GcsStoreError(f"public verification failed: {exc}") from exc
    if info["snapshot"] != snapshot:
        raise GcsStoreError(
            f"verified snapshot {info['snapshot']!r} != pointer snapshot {snapshot!r}"
        )
    return {
        "snapshot": info["snapshot"],
        "release_sha256": info["release_sha256"],
        "current": info["current"],
        "packages": sorted(rec["name"] for rec in info["records"]),
    }


def _cmd_fetch_channels(args: argparse.Namespace) -> dict[str, Any]:
    policy, trust = _load_policy_and_trust(args.policy, args.trust)
    return fetch_channels(
        store=args.store,
        lock_path=args.lock,
        policy=policy,
        trust_keys=trust,
        channels=args.channel,
        base_url=args.base_url,
        bucket=args.bucket,
        api_root=args.api_base_url,
        pointer_only=args.pointer_only,
    )


def _cmd_push(args: argparse.Namespace) -> dict[str, Any]:
    policy, trust = _load_policy_and_trust(args.policy, args.trust)
    return push(
        store=args.store,
        lock_path=args.lock,
        policy=policy,
        trust_keys=trust,
        channel=args.channel,
        base_url=args.base_url,
        bucket=args.bucket,
        api_root=args.api_base_url,
    )


def _cmd_verify_public(args: argparse.Namespace) -> dict[str, Any]:
    policy, trust = _load_policy_and_trust(args.policy, args.trust)
    return verify_public(
        lock_path=args.lock,
        policy=policy,
        trust_keys=trust,
        target_profile=args.target,
        channel=args.channel,
        base_url=args.base_url,
        bucket=args.bucket,
        api_root=args.api_base_url,
        expect_snapshot=args.expect_snapshot,
        expect_sequence=args.expect_sequence,
        expect_release_sha256=args.expect_release_sha256,
        pointer_only=args.pointer_only,
    )


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)

    def add_url_options(p: argparse.ArgumentParser) -> None:
        p.add_argument("--base-url", default=None)
        p.add_argument("--bucket", default=None)
        p.add_argument("--api-base-url", default=None)

    p_fetch = sub.add_parser(
        "fetch-channels", help="download signed channel pointers (and snapshots) from public storage"
    )
    p_fetch.add_argument("--store", required=True, type=Path)
    p_fetch.add_argument("--lock", required=True, type=Path)
    p_fetch.add_argument("--policy", required=True, type=Path)
    p_fetch.add_argument("--trust", required=True, type=Path)
    p_fetch.add_argument("--channel", action="append", required=True)
    p_fetch.add_argument(
        "--pointer-only",
        action="store_true",
        help="download signed channel pointers and snapshot metadata without downloading package objects",
    )
    add_url_options(p_fetch)

    p_push = sub.add_parser(
        "push", help="upload immutable content and conditionally update signed channel pointers"
    )
    p_push.add_argument("--store", required=True, type=Path)
    p_push.add_argument("--lock", required=True, type=Path)
    p_push.add_argument("--policy", required=True, type=Path)
    p_push.add_argument("--trust", required=True, type=Path)
    p_push.add_argument("--channel", required=True)
    add_url_options(p_push)

    p_verify = sub.add_parser(
        "verify-public", help="verify a published channel anonymously via the public URL"
    )
    p_verify.add_argument("--lock", required=True, type=Path)
    p_verify.add_argument("--policy", required=True, type=Path)
    p_verify.add_argument("--trust", required=True, type=Path)
    p_verify.add_argument("--target", required=True)
    p_verify.add_argument("--channel", required=True)
    p_verify.add_argument("--expect-snapshot", default=None)
    p_verify.add_argument("--expect-sequence", type=int, default=None)
    p_verify.add_argument("--expect-release-sha256", default=None)
    p_verify.add_argument(
        "--pointer-only",
        action="store_true",
        help="verify signed channel pointer, release.json/sig and INDEX.v2 without downloading objects",
    )
    add_url_options(p_verify)

    args = parser.parse_args(argv)
    handlers = {
        "fetch-channels": _cmd_fetch_channels,
        "push": _cmd_push,
        "verify-public": _cmd_verify_public,
    }
    try:
        result = handlers[args.command](args)
    except (
        GcsStoreError,
        release.ReleaseError,
        signing.SigningError,
        plan_mod.PlanError,
        OSError,
        ValueError,
    ) as exc:
        print(f"gcs_store: ERROR: {exc}", file=sys.stderr)
        return 1
    print(json.dumps(result, indent=2, sort_keys=True))
    return 0


if __name__ == "__main__":
    sys.exit(main())
