#!/usr/bin/env python3
"""Build the minimal OS01 target SDK archive and sdk.json manifest."""

from __future__ import annotations

import argparse
import hashlib
import io
import json
import os
import sys
import tarfile
from pathlib import Path

LIBC_ARTIFACTS = (
    "usr/lib/crt0.o", "usr/lib/libc.a", "usr/lib/libm.a",
    "usr/lib/libc.so", "usr/lib/libm.so",
)


def _sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def _manifest_files(staging: Path, name: str) -> list[str]:
    manifest = staging / name / "manifest"
    if not manifest.is_file():
        raise RuntimeError(f"missing staging manifest: {manifest}")
    return [line.strip() for line in manifest.read_text(encoding="utf-8").splitlines() if line.strip()]


def build_sdk(args: argparse.Namespace) -> dict:
    staging = Path(args.staging_dir)
    out_dir = Path(args.out_dir)
    link_src = Path(args.linker_script_src)
    if not link_src.is_file():
        raise RuntimeError(f"linker script not found: {link_src}")

    members: dict[str, Path] = {}
    # Target headers come from the kernel-headers and libc staging trees only;
    # third-party/GUI stages are never consulted.
    for stage in ("kernel-headers", "libc"):
        root = staging / stage
        for rel in _manifest_files(staging, stage):
            if not rel.startswith("usr/include/"):
                continue
            if rel in members:
                raise RuntimeError(f"duplicate SDK header path: {rel}")
            src = root / rel
            if not src.is_file():
                raise RuntimeError(f"missing staged header: {src}")
            members[rel] = src
    libc_root = staging / "libc"
    for rel in LIBC_ARTIFACTS:
        src = libc_root / rel
        if not src.is_file():
            raise RuntimeError(f"missing libc SDK artifact: {src}")
        members[rel] = src
    members["usr/lib/user-pie.ld"] = link_src
    members["usr/lib/user-dynamic.mk"] = Path(__file__).with_name("user-dynamic.mk")

    out_dir.mkdir(parents=True, exist_ok=True)
    archive_name = "sdk.tar"
    archive_path = out_dir / archive_name
    tmp = out_dir / (archive_name + ".tmp")
    with tmp.open("wb") as raw:
        with tarfile.open(fileobj=raw, mode="w", format=tarfile.USTAR_FORMAT) as tar:
            for rel in sorted(members):
                data = members[rel].read_bytes()
                info = tarfile.TarInfo(name=rel)
                info.size = len(data)
                info.mtime = 0
                info.mode = 0o644
                info.uid = 0
                info.gid = 0
                info.uname = ""
                info.gname = ""
                tar.addfile(info, io.BytesIO(data))
    os.replace(tmp, archive_path)
    digest = _sha256(archive_path)
    manifest = {
        "format": 1,
        "profile": args.profile,
        "target": args.target,
        "abi": args.abi,
        "toolchain": args.toolchain,
        "archive": archive_name,
        "archive_sha256": digest,
        "linker_script": "usr/lib/user-pie.ld",
        "files": sorted(members),
    }
    sdk_json = out_dir / "sdk.json"
    tmp_json = out_dir / "sdk.json.tmp"
    tmp_json.write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    os.replace(tmp_json, sdk_json)
    return manifest


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--profile", required=True)
    parser.add_argument("--build-dir", required=True)
    parser.add_argument("--staging-dir", required=True)
    parser.add_argument("--out-dir", required=True)
    parser.add_argument("--target", required=True)
    parser.add_argument("--abi", required=True)
    parser.add_argument("--toolchain", required=True)
    parser.add_argument("--linker-script-src", required=True)
    args = parser.parse_args(argv)
    try:
        manifest = build_sdk(args)
    except (OSError, RuntimeError) as exc:
        print(f"sdk: ERROR: {exc}", file=sys.stderr)
        return 1
    print(f"  [pkg-sdk] {args.profile}: {manifest['archive']} sha256={manifest['archive_sha256']}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
