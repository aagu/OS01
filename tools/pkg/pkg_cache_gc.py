#!/usr/bin/env python3
"""Reference-counted garbage collector for GCS ``pkg-cache/``.

Never retires unchanged packages:
  1. Protects every ``output_digest`` referenced in active ``config/packages.lock``
     files and in ``pkg-cache/latest/<profile>.json``.
  2. Protects every ``pkg-cache/by-key/<profile>/<pkg>/<input_key>.json`` entry
     that either (a) is referenced by ``latest/<profile>.json``, (b) produces any
     active lock digest, (c) is among the newest ``keep_recent`` entries for its
     ``(profile, pkg)``, or (d) was created within ``grace_days``.
  3. Protects every ``pkg-cache/objects/sha256/<digest>`` referenced by any
     protected ``by-key`` entry, active lock, or within ``grace_days``.
  4. Deletes ONLY unreferenced, expired ``by-key`` records and orphaned expired
     ``objects/sha256/`` blobs.
"""

from __future__ import annotations

import argparse
import datetime as dt
import json
import os
import sys
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[2]


class PkgCacheGcError(RuntimeError):
    pass


def _parse_rfc3339(ts: str) -> dt.datetime:
    if ts.endswith("Z"):
        ts = ts[:-1] + "+00:00"
    return dt.datetime.fromisoformat(ts).astimezone(dt.timezone.utc)


def _resolve_bucket(policy_path: Path, bucket: str | None) -> str:
    if bucket:
        return bucket
    policy = json.loads(policy_path.read_text(encoding="utf-8"))
    url = (policy.get("store") or {}).get("url") or ""
    parsed = urllib.parse.urlparse(url)
    parts = [p for p in parsed.path.split("/") if p]
    if parsed.netloc == "storage.googleapis.com" and len(parts) == 1:
        return parts[0]
    raise PkgCacheGcError(f"cannot derive GCS bucket from {url!r}; pass --bucket")


def _gcs_api(url: str, *, method: str = "GET", token: str) -> tuple[int, bytes]:
    req = urllib.request.Request(
        url,
        headers={"Authorization": f"Bearer {token}"},
        method=method,
    )
    try:
        with urllib.request.urlopen(req, timeout=60) as resp:
            return resp.status, resp.read()
    except urllib.error.HTTPError as exc:
        return exc.code, exc.read()
    except urllib.error.URLError as exc:
        raise PkgCacheGcError(f"GCS {method} {url} failed: {exc}") from exc


def _list_objects(*, api_root: str, bucket: str, prefix: str, token: str) -> list[dict[str, Any]]:
    bq = urllib.parse.quote(bucket, safe="")
    items: list[dict[str, Any]] = []
    page_token: str | None = None
    while True:
        params: dict[str, str] = {"prefix": prefix}
        if page_token:
            params["pageToken"] = page_token
        status, body = _gcs_api(
            f"{api_root.rstrip('/')}/storage/v1/b/{bq}/o?{urllib.parse.urlencode(params)}",
            token=token,
        )
        if status != 200:
            raise PkgCacheGcError(f"GCS list failed for {prefix} (HTTP {status})")
        doc = json.loads(body.decode("utf-8"))
        items.extend(doc.get("items") or [])
        page_token = doc.get("nextPageToken")
        if not page_token:
            break
    return items


def _download_json(*, api_root: str, bucket: str, name: str, token: str) -> dict[str, Any] | None:
    bq = urllib.parse.quote(bucket, safe="")
    oq = urllib.parse.quote(name, safe="")
    status, body = _gcs_api(
        f"{api_root.rstrip('/')}/storage/v1/b/{bq}/o/{oq}?alt=media",
        token=token,
    )
    if status != 200:
        return None
    try:
        return json.loads(body.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError):
        return None


def _delete_object(*, api_root: str, bucket: str, name: str, token: str) -> None:
    bq = urllib.parse.quote(bucket, safe="")
    oq = urllib.parse.quote(name, safe="")
    status, body = _gcs_api(
        f"{api_root.rstrip('/')}/storage/v1/b/{bq}/o/{oq}",
        method="DELETE",
        token=token,
    )
    if status not in (200, 204, 404):
        raise PkgCacheGcError(f"GCS delete failed for {name} (HTTP {status}): {body[:300]!r}")


def gc_pkg_cache(
    *,
    lock_paths: list[Path],
    policy_path: Path,
    bucket: str | None = None,
    prefix: str = "pkg-cache",
    grace_days: int = 14,
    keep_recent: int = 2,
    api_root: str = "https://storage.googleapis.com",
    token: str | None = None,
    dry_run: bool = False,
    now: dt.datetime | None = None,
) -> dict[str, Any]:
    resolved_bucket = _resolve_bucket(policy_path, bucket)
    auth_token = token or os.environ.get("GCS_ACCESS_TOKEN") or ""
    if not auth_token:
        raise PkgCacheGcError("GCS_ACCESS_TOKEN is required for pkg-cache gc")

    now_utc = (now or dt.datetime.now(dt.timezone.utc)).astimezone(dt.timezone.utc)
    cutoff = now_utc - dt.timedelta(days=grace_days)
    clean = prefix.strip("/")

    # 1. Collect all active lock output digests, by-key refs, and profiles.
    active_digests: set[str] = set()
    latest_by_keys: set[str] = set()
    profiles: set[str] = set()
    for lp in lock_paths:
        lock = json.loads(lp.read_text(encoding="utf-8"))
        if lock.get("format") == 3:
            ext_pkgs = lock.get("packages") or {}
            for profile in (lock.get("targets") or {}).keys():
                profiles.add(profile)
                for pkg_name, spec in ext_pkgs.items():
                    ver = spec.get("version") if isinstance(spec, dict) else None
                    if not isinstance(ver, str) or not ver:
                        continue
                    ver_doc = _download_json(
                        api_root=api_root,
                        bucket=resolved_bucket,
                        name=f"{clean}/by-version/{profile}/{pkg_name}/{ver}.json",
                        token=auth_token,
                    )
                    if not isinstance(ver_doc, dict):
                        continue
                    ik = ver_doc.get("input_key")
                    if isinstance(ik, str) and ik:
                        latest_by_keys.add(f"{clean}/by-key/{profile}/{pkg_name}/{ik}.json")
                    for out_meta in (ver_doc.get("outputs") or {}).values():
                        d = out_meta.get("digest") if isinstance(out_meta, dict) else None
                        if isinstance(d, str) and len(d) == 64:
                            active_digests.add(d)
            continue
        for profile, target_entry in (lock.get("targets") or {}).items():
            profiles.add(profile)
            for pkg_entry in (target_entry.get("packages") or {}).values():
                if pkg_entry.get("source") != "external":
                    continue
                for out_entry in (pkg_entry.get("outputs") or {}).values():
                    d = out_entry.get("digest")
                    if isinstance(d, str) and len(d) == 64:
                        active_digests.add(d)

    # 2. Collect latest pointer input_keys & digests.
    for profile in sorted(profiles):
        latest_doc = _download_json(
            api_root=api_root,
            bucket=resolved_bucket,
            name=f"{clean}/latest/{profile}.json",
            token=auth_token,
        )
        if not isinstance(latest_doc, dict):
            continue
        for pkg_name, rec in (latest_doc.get("packages") or {}).items():
            if not isinstance(rec, dict):
                continue
            ik = rec.get("input_key")
            if isinstance(ik, str) and ik:
                latest_by_keys.add(f"{clean}/by-key/{profile}/{pkg_name}/{ik}.json")
            for out_meta in (rec.get("outputs") or {}).values():
                d = out_meta.get("digest") if isinstance(out_meta, dict) else None
                if isinstance(d, str) and len(d) == 64:
                    active_digests.add(d)

    # 3. Classify by-key records per (profile, pkg).
    by_key_prefix = f"{clean}/by-key/"
    by_key_objs = _list_objects(
        api_root=api_root, bucket=resolved_bucket, prefix=by_key_prefix, token=auth_token
    )
    grouped: dict[tuple[str, str], list[tuple[dt.datetime, dict[str, Any]]]] = {}
    for obj in by_key_objs:
        name = obj.get("name", "")
        parts = name[len(by_key_prefix):].split("/")
        if len(parts) != 3:
            continue
        created = _parse_rfc3339(obj["timeCreated"])
        grouped.setdefault((parts[0], parts[1]), []).append((created, obj))

    recent_by_keys: set[str] = set()
    if keep_recent > 0:
        for entries in grouped.values():
            entries.sort(key=lambda pair: pair[0], reverse=True)
            for _, obj in entries[:keep_recent]:
                recent_by_keys.add(obj["name"])

    protected_digests = set(active_digests)
    deleted_by_keys: list[str] = []
    reclaimed_bytes = 0

    for entries in grouped.values():
        for created, obj in entries:
            name = obj["name"]
            doc = _download_json(api_root=api_root, bucket=resolved_bucket, name=name, token=auth_token)
            rec_digests: set[str] = set()
            if isinstance(doc, dict):
                for out_meta in (doc.get("outputs") or {}).values():
                    d = out_meta.get("digest") if isinstance(out_meta, dict) else None
                    if isinstance(d, str) and len(d) == 64:
                        rec_digests.add(d)

            keep = (
                name in latest_by_keys
                or name in recent_by_keys
                or created >= cutoff
                or bool(rec_digests & active_digests)
            )
            if keep:
                protected_digests.update(rec_digests)
            else:
                if not dry_run:
                    _delete_object(api_root=api_root, bucket=resolved_bucket, name=name, token=auth_token)
                deleted_by_keys.append(name)
                reclaimed_bytes += int(obj.get("size", 0))

    # 4. Sweep unreferenced expired objects/sha256/<digest>.
    obj_prefix = f"{clean}/objects/sha256/"
    sha_objs = _list_objects(
        api_root=api_root, bucket=resolved_bucket, prefix=obj_prefix, token=auth_token
    )
    deleted_objects: list[str] = []
    for obj in sha_objs:
        name = obj.get("name", "")
        digest = name[len(obj_prefix):]
        if "/" in digest or not digest:
            continue
        created = _parse_rfc3339(obj["timeCreated"])
        if digest in protected_digests or created >= cutoff:
            continue
        if not dry_run:
            _delete_object(api_root=api_root, bucket=resolved_bucket, name=name, token=auth_token)
        deleted_objects.append(name)
        reclaimed_bytes += int(obj.get("size", 0))

    return {
        "bucket": resolved_bucket,
        "dry_run": dry_run,
        "grace_days": grace_days,
        "keep_recent": keep_recent,
        "protected_digest_count": len(protected_digests),
        "deleted_by_keys": sorted(deleted_by_keys),
        "deleted_objects": sorted(deleted_objects),
        "reclaimed_bytes": reclaimed_bytes,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Reference-counted GCS pkg-cache garbage collector")
    parser.add_argument("--lock", action="append", required=True, type=Path)
    parser.add_argument("--policy", default=ROOT / "config" / "ospkg" / "release-policy.json", type=Path)
    parser.add_argument("--bucket", default=None)
    parser.add_argument("--prefix", default="pkg-cache")
    parser.add_argument("--grace-days", type=int, default=14)
    parser.add_argument("--keep-recent", type=int, default=2)
    parser.add_argument("--api-root", default="https://storage.googleapis.com")
    parser.add_argument("--dry-run", action="store_true")
    args = parser.parse_args(argv)
    try:
        res = gc_pkg_cache(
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
    except PkgCacheGcError as exc:
        print(f"pkg_cache_gc: error: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
