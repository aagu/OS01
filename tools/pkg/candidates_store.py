#!/usr/bin/env python3
"""Fetch lock-addressed candidate bundles from GCS and garbage-collect stale ones.

Candidate layout under ``gs://<bucket>/candidates/``:
  candidates/<recipes_commit>/<profile>/<sdk_sha256>/
    candidate-packages.tar.gz
    candidate-manifest.json
    candidate-bundle.json

Subcommands:
  fetch  Download candidate bundle for a profile pinned in config/packages.lock,
         verify every digest and lock field, and extract safely into --out-dir.
  gc     List candidates/ objects in GCS, protect active lock entries, recent N
         candidates per profile, and a grace window, then delete expired entries.
"""

from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import io
import json
import os
import shutil
import sys
import tarfile
import tempfile
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path
from typing import Any


class CandidateStoreError(RuntimeError):
    pass


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _resolve_store_url_and_bucket(
    policy_path: Path,
    *,
    base_url: str | None = None,
    bucket: str | None = None,
) -> tuple[str, str]:
    policy = json.loads(policy_path.read_text(encoding="utf-8"))
    store = policy.get("store") or {}
    resolved_url = (base_url or store.get("url") or "").rstrip("/")
    if not resolved_url:
        raise CandidateStoreError(f"store.url missing in {policy_path}")

    resolved_bucket = bucket
    if not resolved_bucket:
        parsed = urllib.parse.urlparse(resolved_url)
        parts = [p for p in parsed.path.split("/") if p]
        if parsed.netloc == "storage.googleapis.com" and len(parts) == 1:
            resolved_bucket = parts[0]
        elif base_url is None:
            raise CandidateStoreError(
                f"cannot derive GCS bucket from store.url {resolved_url!r}; pass --bucket"
            )
        else:
            resolved_bucket = parts[-1] if parts else "craton-repo"
    return resolved_url, resolved_bucket


def _http_get(url: str, *, timeout: int = 120) -> bytes:
    req = urllib.request.Request(url, method="GET")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            return resp.read()
    except urllib.error.HTTPError as exc:
        body = exc.read().decode("utf-8", errors="replace")[:400]
        raise CandidateStoreError(f"GET {url} failed (HTTP {exc.code}): {body}") from exc
    except urllib.error.URLError as exc:
        raise CandidateStoreError(f"GET {url} failed: {exc}") from exc


def _gcs_api_request(
    url: str,
    *,
    method: str = "GET",
    token: str,
    timeout: int = 60,
) -> tuple[int, bytes]:
    req = urllib.request.Request(
        url,
        headers={"Authorization": f"Bearer {token}"},
        method=method,
    )
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            return resp.status, resp.read()
    except urllib.error.HTTPError as exc:
        return exc.code, exc.read()
    except urllib.error.URLError as exc:
        raise CandidateStoreError(f"GCS API {method} {url} failed: {exc}") from exc


def _safe_extract_tar_gz(archive_bytes: bytes, dest: Path) -> None:
    dest.mkdir(parents=True, exist_ok=True)
    dest_resolved = dest.resolve()
    try:
        with tarfile.open(fileobj=io.BytesIO(archive_bytes), mode="r:gz") as tf:
            members = tf.getmembers()
            for member in members:
                rel = Path(member.name)
                if rel.is_absolute() or ".." in rel.parts:
                    raise CandidateStoreError(f"unsafe archive path: {member.name!r}")
                target = (dest_resolved / rel).resolve()
                try:
                    target.relative_to(dest_resolved)
                except ValueError as exc:
                    raise CandidateStoreError(f"archive member escapes destination: {member.name!r}") from exc
                if member.isdir():
                    target.mkdir(parents=True, exist_ok=True)
                elif member.isreg():
                    target.parent.mkdir(parents=True, exist_ok=True)
                    src = tf.extractfile(member)
                    if src is None:
                        raise CandidateStoreError(f"unable to read archive member: {member.name!r}")
                    data = src.read()
                    target.write_bytes(data)
                    os.chmod(target, member.mode & 0o777)
                elif member.issym():
                    link = Path(member.linkname)
                    if link.is_absolute():
                        raise CandidateStoreError(f"absolute symlink rejected: {member.name!r} -> {member.linkname!r}")
                    resolved_link = (target.parent / link).resolve()
                    try:
                        resolved_link.relative_to(dest_resolved)
                    except ValueError as exc:
                        raise CandidateStoreError(
                            f"escaping symlink rejected: {member.name!r} -> {member.linkname!r}"
                        ) from exc
                    target.parent.mkdir(parents=True, exist_ok=True)
                    if target.exists() or target.is_symlink():
                        target.unlink()
                    os.symlink(member.linkname, target)
                else:
                    raise CandidateStoreError(f"unsupported tar member type for {member.name!r}")
    except (tarfile.TarError, OSError) as exc:
        raise CandidateStoreError(f"failed to extract candidate archive: {exc}") from exc


def fetch_candidates(
    *,
    lock_path: Path,
    profile: str,
    policy_path: Path,
    out_dir: Path,
    manifest_out: Path | None = None,
    prefix: str = "candidates",
    base_url: str | None = None,
) -> dict[str, Any]:
    lock = json.loads(lock_path.read_text(encoding="utf-8"))
    targets = lock.get("targets") or {}
    if profile not in targets:
        raise CandidateStoreError(f"profile {profile!r} not found in {lock_path}")
    entry = targets[profile]
    recipes_commit = entry["recipes_commit"]
    sdk_sha256 = entry["sdk_sha256"]

    store_url, _ = _resolve_store_url_and_bucket(policy_path, base_url=base_url)
    clean_prefix = prefix.strip("/")
    rel_prefix = f"{clean_prefix}/{recipes_commit}/{profile}/{sdk_sha256}"
    prefix_url = f"{store_url}/{rel_prefix}"

    bundle_bytes = _http_get(f"{prefix_url}/candidate-bundle.json")
    try:
        bundle = json.loads(bundle_bytes.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise CandidateStoreError(f"invalid candidate-bundle.json: {exc}") from exc

    if bundle.get("format") != 1:
        raise CandidateStoreError(f"unsupported candidate bundle format: {bundle.get('format')!r}")
    for field, expected in (
        ("recipes_commit", recipes_commit),
        ("profile", profile),
        ("sdk_sha256", sdk_sha256),
        ("target", entry["target"]),
        ("arch", entry["arch"]),
        ("platform", entry["platform"]),
        ("abi", entry["abi"]),
    ):
        if bundle.get(field) != expected:
            raise CandidateStoreError(
                f"candidate-bundle.json {field}={bundle.get(field)!r} does not match lock {expected!r}"
            )

    manifest_name = bundle.get("manifest") or "candidate-manifest.json"
    archive_name = bundle.get("archive") or "candidate-packages.tar.gz"
    if "/" in manifest_name or "/" in archive_name or ".." in manifest_name or ".." in archive_name:
        raise CandidateStoreError("unsafe filename in candidate-bundle.json")

    manifest_bytes = _http_get(f"{prefix_url}/{manifest_name}")
    if _sha256_bytes(manifest_bytes) != bundle.get("manifest_sha256"):
        raise CandidateStoreError(
            f"candidate-manifest.json sha256 mismatch: {_sha256_bytes(manifest_bytes)} != {bundle.get('manifest_sha256')}"
        )

    manifest = json.loads(manifest_bytes.decode("utf-8"))
    for field, expected in (
        ("recipes_commit", recipes_commit),
        ("profile", profile),
        ("sdk_sha256", sdk_sha256),
        ("target", entry["target"]),
        ("arch", entry["arch"]),
        ("platform", entry["platform"]),
        ("abi", entry["abi"]),
    ):
        if manifest.get(field) != expected:
            raise CandidateStoreError(
                f"candidate-manifest.json {field}={manifest.get(field)!r} does not match lock {expected!r}"
            )

    archive_bytes = _http_get(f"{prefix_url}/{archive_name}")
    if _sha256_bytes(archive_bytes) != bundle.get("archive_sha256"):
        raise CandidateStoreError(
            f"candidate archive sha256 mismatch: {_sha256_bytes(archive_bytes)} != {bundle.get('archive_sha256')}"
        )

    out_resolved = out_dir.resolve()
    out_resolved.parent.mkdir(parents=True, exist_ok=True)
    tmp_dir = Path(tempfile.mkdtemp(prefix=f".{out_resolved.name}.fetch.", dir=out_resolved.parent))
    try:
        _safe_extract_tar_gz(archive_bytes, tmp_dir)
        if not list(tmp_dir.rglob("candidate.json")):
            raise CandidateStoreError("extracted candidate archive contains no candidate.json")
        if out_resolved.exists():
            shutil.rmtree(out_resolved)
        tmp_dir.replace(out_resolved)
    except Exception:
        shutil.rmtree(tmp_dir, ignore_errors=True)
        raise

    if manifest_out is not None:
        m_out = manifest_out.resolve()
        m_out.parent.mkdir(parents=True, exist_ok=True)
        m_out.write_bytes(manifest_bytes)

    return {
        "profile": profile,
        "prefix": rel_prefix,
        "out_dir": str(out_resolved),
        "manifest_out": str(manifest_out.resolve()) if manifest_out else None,
        "archive_sha256": bundle["archive_sha256"],
        "packages": sorted(manifest.get("packages", {}).keys()),
    }


def _parse_rfc3339(ts: str) -> dt.datetime:
    if ts.endswith("Z"):
        ts = ts[:-1] + "+00:00"
    return dt.datetime.fromisoformat(ts).astimezone(dt.timezone.utc)


def _list_gcs_objects(
    *,
    api_root: str,
    bucket: str,
    prefix: str,
    token: str,
) -> list[dict[str, Any]]:
    bucket_q = urllib.parse.quote(bucket, safe="")
    items: list[dict[str, Any]] = []
    page_token: str | None = None
    while True:
        params: dict[str, str] = {"prefix": prefix}
        if page_token:
            params["pageToken"] = page_token
        url = f"{api_root.rstrip('/')}/storage/v1/b/{bucket_q}/o?{urllib.parse.urlencode(params)}"
        status, body = _gcs_api_request(url, method="GET", token=token)
        if status != 200:
            raise CandidateStoreError(
                f"GCS list failed for gs://{bucket}/{prefix} (HTTP {status}): {body.decode('utf-8', errors='replace')[:400]}"
            )
        doc = json.loads(body.decode("utf-8"))
        items.extend(doc.get("items") or [])
        page_token = doc.get("nextPageToken")
        if not page_token:
            break
    return items


def _delete_gcs_object(*, api_root: str, bucket: str, name: str, token: str) -> None:
    bucket_q = urllib.parse.quote(bucket, safe="")
    obj_q = urllib.parse.quote(name, safe="")
    url = f"{api_root.rstrip('/')}/storage/v1/b/{bucket_q}/o/{obj_q}"
    status, body = _gcs_api_request(url, method="DELETE", token=token)
    if status not in (200, 204, 404):
        raise CandidateStoreError(
            f"GCS delete failed for gs://{bucket}/{name} (HTTP {status}): {body.decode('utf-8', errors='replace')[:400]}"
        )


def gc_candidates(
    *,
    lock_paths: list[Path],
    policy_path: Path,
    bucket: str | None = None,
    prefix: str = "candidates",
    grace_days: int = 14,
    keep_recent: int = 2,
    api_root: str = "https://storage.googleapis.com",
    token: str | None = None,
    dry_run: bool = False,
    now: dt.datetime | None = None,
) -> dict[str, Any]:
    if grace_days < 0 or keep_recent < 0:
        raise CandidateStoreError("grace_days and keep_recent must be non-negative")

    _, resolved_bucket = _resolve_store_url_and_bucket(policy_path, bucket=bucket)
    auth_token = token or os.environ.get("GCS_ACCESS_TOKEN") or ""
    if not auth_token:
        raise CandidateStoreError("GCS_ACCESS_TOKEN is required for candidates gc")

    locked_keys: set[tuple[str, str, str]] = set()
    for lp in lock_paths:
        lock = json.loads(lp.read_text(encoding="utf-8"))
        for profile, entry in (lock.get("targets") or {}).items():
            rc = entry.get("recipes_commit")
            sha = entry.get("sdk_sha256")
            if isinstance(rc, str) and isinstance(sha, str):
                locked_keys.add((rc, profile, sha))

    clean_prefix = prefix.strip("/") + "/"
    objects = _list_gcs_objects(
        api_root=api_root,
        bucket=resolved_bucket,
        prefix=clean_prefix,
        token=auth_token,
    )

    groups: dict[tuple[str, str, str], list[dict[str, Any]]] = {}
    for obj in objects:
        name = obj.get("name", "")
        if not name.startswith(clean_prefix):
            continue
        rest = name[len(clean_prefix):].split("/")
        if len(rest) < 4:
            continue
        key = (rest[0], rest[1], rest[2])
        groups.setdefault(key, []).append(obj)

    now_utc = (now or dt.datetime.now(dt.timezone.utc)).astimezone(dt.timezone.utc)
    cutoff = now_utc - dt.timedelta(days=grace_days)

    # Determine newest timestamp per candidate group and top-N recent per profile.
    group_latest: dict[tuple[str, str, str], dt.datetime] = {}
    by_profile: dict[str, list[tuple[dt.datetime, tuple[str, str, str]]]] = {}
    for key, objs in groups.items():
        latest = max(_parse_rfc3339(o["timeCreated"]) for o in objs if "timeCreated" in o)
        group_latest[key] = latest
        by_profile.setdefault(key[1], []).append((latest, key))

    recent_protected: set[tuple[str, str, str]] = set()
    if keep_recent > 0:
        for profile, entries in by_profile.items():
            entries.sort(key=lambda pair: pair[0], reverse=True)
            for _, key in entries[:keep_recent]:
                recent_protected.add(key)

    protected: list[dict[str, Any]] = []
    deleted: list[dict[str, Any]] = []
    reclaimed_bytes = 0

    for key in sorted(groups.keys()):
        objs = groups[key]
        latest = group_latest[key]
        reasons: list[str] = []
        if key in locked_keys:
            reasons.append("active-lock")
        if key in recent_protected:
            reasons.append(f"recent-{keep_recent}")
        if latest >= cutoff:
            reasons.append(f"grace-{grace_days}d")

        key_str = f"{clean_prefix}{key[0]}/{key[1]}/{key[2]}"
        size = sum(int(o.get("size", 0)) for o in objs)
        if reasons:
            protected.append({"prefix": key_str, "reasons": reasons, "bytes": size})
            continue

        if not dry_run:
            for obj in objs:
                _delete_gcs_object(
                    api_root=api_root,
                    bucket=resolved_bucket,
                    name=obj["name"],
                    token=auth_token,
                )
        reclaimed_bytes += size
        deleted.append({"prefix": key_str, "objects": len(objs), "bytes": size})

    return {
        "bucket": resolved_bucket,
        "dry_run": dry_run,
        "grace_days": grace_days,
        "keep_recent": keep_recent,
        "protected": protected,
        "deleted": deleted,
        "reclaimed_bytes": reclaimed_bytes,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Fetch and GC OS01 GCS candidate packages")
    sub = parser.add_subparsers(dest="cmd", required=True)

    f = sub.add_parser("fetch", help="Fetch and verify candidate packages pinned by packages.lock")
    f.add_argument("--lock", required=True, type=Path, help="Path to config/packages.lock")
    f.add_argument("--profile", required=True, help="Target profile name (e.g. x86_64-clang)")
    f.add_argument(
        "--policy",
        default=Path("config/ospkg/release-policy.json"),
        type=Path,
        help="Path to release-policy.json",
    )
    f.add_argument("--out-dir", required=True, type=Path, help="Extraction directory for p-candidates")
    f.add_argument("--manifest-out", default=None, type=Path, help="Optional output path for candidate-manifest.json")
    f.add_argument("--prefix", default="candidates", help="Bucket object prefix")
    f.add_argument("--base-url", default=None, help="Override store base URL (for testing)")

    g = sub.add_parser("gc", help="Garbage-collect expired unprotected candidate bundles in GCS")
    g.add_argument(
        "--lock",
        action="append",
        required=True,
        type=Path,
        help="Active packages.lock path(s) to protect (repeatable)",
    )
    g.add_argument(
        "--policy",
        default=Path("config/ospkg/release-policy.json"),
        type=Path,
        help="Path to release-policy.json",
    )
    g.add_argument("--bucket", default=None, help="Override GCS bucket name")
    g.add_argument("--prefix", default="candidates", help="Bucket object prefix")
    g.add_argument("--grace-days", type=int, default=14, help="Keep candidates newer than N days")
    g.add_argument("--keep-recent", type=int, default=2, help="Always keep newest N candidates per profile")
    g.add_argument("--api-root", default="https://storage.googleapis.com", help="GCS JSON API root")
    g.add_argument("--dry-run", action="store_true", help="Report deletions without modifying GCS")

    args = parser.parse_args(argv)
    try:
        if args.cmd == "fetch":
            res = fetch_candidates(
                lock_path=args.lock,
                profile=args.profile,
                policy_path=args.policy,
                out_dir=args.out_dir,
                manifest_out=args.manifest_out,
                prefix=args.prefix,
                base_url=args.base_url,
            )
            print(json.dumps(res, indent=2, sort_keys=True))
            return 0
        if args.cmd == "gc":
            res = gc_candidates(
                lock_paths=args.lock,
                policy_path=args.policy,
                bucket=args.bucket,
                prefix=args.prefix,
                grace_days=args.grace_days,
                keep_recent=args.keep_recent,
                api_root=args.api_root,
                dry_run=args.dry_run,
            )
            print(json.dumps(res, indent=2, sort_keys=True))
            return 0
    except CandidateStoreError as exc:
        print(f"candidates_store: error: {exc}", file=sys.stderr)
        return 1
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
