#!/usr/bin/env python3
"""Publish minimal OS01 SDK bundles to GCS for os01-packages auto-resolution.

Layout under ``gs://<bucket>/sdk/<profile>/``:
  sdk/<profile>/<archive_sha256>/sdk-bundle.zip  (immutable, contains sdk.json + sdk.tar)
  sdk/<profile>/<archive_sha256>/meta.json       (immutable metadata for exact-sha lookups)
  sdk/<profile>/latest.json                      (mutable pointer for zero-input builds)
"""

from __future__ import annotations

import argparse
import io
import json
import os
import sys
import urllib.error
import urllib.parse
import urllib.request
import zipfile
from pathlib import Path
from typing import Any


class SdkPublishError(RuntimeError):
    pass


PROFILE_PLATFORMS = {
    "x86_64-clang": "x86_64-uefi",
    "aarch64-clang": "qemu-virt",
}


ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.pkg._common import sha256_bytes as _sha256_bytes  # noqa: E402


def build_sdk_bundle_zip(sdk_dir: Path) -> tuple[dict[str, Any], bytes]:
    sdk_json_path = sdk_dir / "sdk.json"
    if not sdk_json_path.is_file():
        raise SdkPublishError(f"sdk.json not found in {sdk_dir}")
    sdk = json.loads(sdk_json_path.read_text(encoding="utf-8"))
    archive_rel = sdk.get("archive")
    if not isinstance(archive_rel, str) or not archive_rel:
        raise SdkPublishError("sdk.json missing archive")
    archive_path = (sdk_dir / archive_rel).resolve()
    if not archive_path.is_file():
        raise SdkPublishError(f"SDK archive not found: {archive_path}")
    archive_bytes = archive_path.read_bytes()
    if _sha256_bytes(archive_bytes) != sdk.get("archive_sha256"):
        raise SdkPublishError("sdk.tar sha256 does not match sdk.json archive_sha256")

    buf = io.BytesIO()
    with zipfile.ZipFile(buf, mode="w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as zf:
        for arcname, payload in sorted(
            [
                ("sdk.json", sdk_json_path.read_bytes()),
                (archive_rel, archive_bytes),
            ]
        ):
            zi = zipfile.ZipInfo(filename=arcname, date_time=(1980, 1, 1, 0, 0, 0))
            zi.compress_type = zipfile.ZIP_DEFLATED
            zi.external_attr = 0o644 << 16
            zf.writestr(zi, payload)
    return sdk, buf.getvalue()


def _gcs_request(
    url: str,
    *,
    method: str = "GET",
    token: str,
    data: bytes | None = None,
    content_type: str | None = None,
    timeout: int = 120,
) -> tuple[int, bytes]:
    headers = {"Authorization": f"Bearer {token}"}
    if content_type:
        headers["Content-Type"] = content_type
    req = urllib.request.Request(url, data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            return resp.status, resp.read()
    except urllib.error.HTTPError as exc:
        return exc.code, exc.read()
    except urllib.error.URLError as exc:
        raise SdkPublishError(f"GCS {method} {url} failed: {exc}") from exc


def _upload_immutable(
    *, api_root: str, bucket: str, name: str, data: bytes, content_type: str, token: str
) -> str:
    bucket_q = urllib.parse.quote(bucket, safe="")
    q = urllib.parse.urlencode({"uploadType": "media", "name": name, "ifGenerationMatch": "0"})
    status, body = _gcs_request(
        f"{api_root.rstrip('/')}/upload/storage/v1/b/{bucket_q}/o?{q}",
        method="POST",
        token=token,
        data=data,
        content_type=content_type,
    )
    if status in (200, 201):
        return "uploaded"
    if status != 412:
        raise SdkPublishError(f"GCS upload failed for {name} (HTTP {status}): {body[:300]!r}")
    obj_q = urllib.parse.quote(name, safe="")
    dl_status, existing = _gcs_request(
        f"{api_root.rstrip('/')}/storage/v1/b/{bucket_q}/o/{obj_q}?alt=media",
        method="GET",
        token=token,
    )
    if dl_status != 200 or _sha256_bytes(existing) != _sha256_bytes(data):
        raise SdkPublishError(f"immutable conflict for gs://{bucket}/{name}")
    return "exists-verified"


def _upload_mutable(
    *, api_root: str, bucket: str, name: str, data: bytes, content_type: str, token: str
) -> str:
    bucket_q = urllib.parse.quote(bucket, safe="")
    obj_q = urllib.parse.quote(name, safe="")
    status, body = _gcs_request(
        f"{api_root.rstrip('/')}/storage/v1/b/{bucket_q}/o/{obj_q}",
        method="GET",
        token=token,
    )
    if status == 200:
        gen = str(json.loads(body.decode("utf-8"))["generation"])
    elif status == 404:
        gen = "0"
    else:
        raise SdkPublishError(f"failed to query generation for {name} (HTTP {status})")
    q = urllib.parse.urlencode({"uploadType": "media", "name": name, "ifGenerationMatch": gen})
    up_status, up_body = _gcs_request(
        f"{api_root.rstrip('/')}/upload/storage/v1/b/{bucket_q}/o?{q}",
        method="POST",
        token=token,
        data=data,
        content_type=content_type,
    )
    if up_status not in (200, 201):
        raise SdkPublishError(f"failed to update {name} (HTTP {up_status}): {up_body[:300]!r}")
    return "updated"


def publish_sdk(
    *,
    sdk_dir: Path,
    bucket: str = "craton-repo",
    platform: str | None = None,
    api_root: str = "https://storage.googleapis.com",
    public_base_url: str | None = None,
    token: str | None = None,
    dry_run: bool = False,
) -> dict[str, Any]:
    sdk, bundle_bytes = build_sdk_bundle_zip(sdk_dir)
    profile = sdk["profile"]
    archive_sha = sdk["archive_sha256"]
    resolved_platform = platform or PROFILE_PLATFORMS.get(profile)
    if not resolved_platform:
        raise SdkPublishError(f"cannot infer platform for profile {profile!r}; pass --platform")

    base_url = (public_base_url or f"https://storage.googleapis.com/{bucket}").rstrip("/")
    bundle_obj = f"sdk/{profile}/{archive_sha}/sdk-bundle.zip"
    meta_obj = f"sdk/{profile}/{archive_sha}/meta.json"
    latest_obj = f"sdk/{profile}/latest.json"

    meta = {
        "format": 1,
        "profile": profile,
        "target": sdk["target"],
        "abi": sdk["abi"],
        "platform": resolved_platform,
        "toolchain": sdk.get("toolchain", ""),
        "archive_sha256": archive_sha,
        "bundle_url": f"{base_url}/{bundle_obj}",
        "bundle_sha256": _sha256_bytes(bundle_bytes),
        "bundle_size": len(bundle_bytes),
    }
    meta_bytes = (json.dumps(meta, indent=2, sort_keys=True) + "\n").encode("utf-8")

    objects: dict[str, str] = {}
    if dry_run:
        objects = {bundle_obj: "dry-run", meta_obj: "dry-run", latest_obj: "dry-run"}
    else:
        auth_token = token or os.environ.get("GCS_ACCESS_TOKEN") or ""
        if not auth_token:
            raise SdkPublishError("GCS_ACCESS_TOKEN is required when --dry-run is not set")
        objects[bundle_obj] = _upload_immutable(
            api_root=api_root,
            bucket=bucket,
            name=bundle_obj,
            data=bundle_bytes,
            content_type="application/zip",
            token=auth_token,
        )
        objects[meta_obj] = _upload_immutable(
            api_root=api_root,
            bucket=bucket,
            name=meta_obj,
            data=meta_bytes,
            content_type="application/json",
            token=auth_token,
        )
        objects[latest_obj] = _upload_mutable(
            api_root=api_root,
            bucket=bucket,
            name=latest_obj,
            data=meta_bytes,
            content_type="application/json",
            token=auth_token,
        )
    return {"bucket": bucket, "meta": meta, "objects": objects}


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Publish minimal OS01 SDK bundle to GCS")
    parser.add_argument("--sdk-dir", required=True, type=Path, help="Path to build/<profile>/pkg/sdk")
    parser.add_argument("--bucket", default=os.environ.get("GCS_BUCKET", "craton-repo"))
    parser.add_argument("--platform", default=None)
    parser.add_argument("--api-root", default="https://storage.googleapis.com")
    parser.add_argument("--dry-run", action="store_true")
    args = parser.parse_args(argv)
    try:
        res = publish_sdk(
            sdk_dir=args.sdk_dir,
            bucket=args.bucket,
            platform=args.platform,
            api_root=args.api_root,
            dry_run=args.dry_run,
        )
        print(json.dumps(res, indent=2, sort_keys=True))
        return 0
    except SdkPublishError as exc:
        print(f"sdk_publish: error: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
