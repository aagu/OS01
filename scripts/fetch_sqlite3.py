#!/usr/bin/env python3
"""Fetch and SHA-256-verify the SQLite3 amalgamation listed in thirdpart/sqlite3.manifest."""

from __future__ import annotations

import hashlib
import os
import pathlib
import shutil
import sys
import tempfile
import urllib.request
import zipfile

REQUIRED_FILES = ("sqlite3.c", "shell.c", "sqlite3.h", "sqlite3ext.h")


def parse_manifest(path: pathlib.Path) -> dict[str, str]:
    data: dict[str, str] = {}
    for raw in path.read_text(encoding="utf-8").splitlines():
        line = raw.strip()
        if not line or line.startswith("#") or ":=" not in line:
            continue
        key, val = line.split(":=", 1)
        data[key.strip()] = val.strip()
    return data


def sha256_file(path: pathlib.Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fp:
        for chunk in iter(lambda: fp.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def main() -> int:
    repo_root = pathlib.Path(__file__).resolve().parent.parent
    manifest_path = repo_root / "thirdpart" / "sqlite3.manifest"
    manifest = parse_manifest(manifest_path)

    src_dir = repo_root / manifest["SQLITE3_SOURCE"]
    url = manifest["SQLITE3_URL"]
    expected_sha256 = manifest["SQLITE3_SHA256"].lower()

    if all((src_dir / name).is_file() for name in REQUIRED_FILES):
        return 0

    local_archive = os.environ.get("SQLITE3_ARCHIVE_PATH")
    tmp_dir = pathlib.Path(tempfile.mkdtemp(prefix="os01-sqlite3-"))
    try:
        if local_archive:
            archive_path = pathlib.Path(local_archive)
            if not archive_path.is_file():
                print(f"[sqlite3] ERROR: SQLITE3_ARCHIVE_PATH not found: {archive_path}", file=sys.stderr)
                return 1
        else:
            archive_path = tmp_dir / manifest["SQLITE3_ARCHIVE"]
            print(f"  [sqlite3] FETCH {url}")
            req = urllib.request.Request(
                url,
                headers={"User-Agent": "OS01-fetch-sqlite3/1.0"},
            )
            with urllib.request.urlopen(req, timeout=60) as resp, archive_path.open("wb") as out:
                shutil.copyfileobj(resp, out)

        actual_sha256 = sha256_file(archive_path).lower()
        if actual_sha256 != expected_sha256:
            print(
                f"[sqlite3] ERROR: SHA-256 mismatch for {archive_path}\n"
                f"  expected: {expected_sha256}\n"
                f"  actual:   {actual_sha256}",
                file=sys.stderr,
            )
            return 1

        extract_dir = tmp_dir / "extracted"
        extract_dir.mkdir(parents=True, exist_ok=True)
        with zipfile.ZipFile(archive_path, "r") as zf:
            zf.extractall(extract_dir)

        found: dict[str, pathlib.Path] = {}
        for p in extract_dir.rglob("*"):
            if p.is_file() and p.name in REQUIRED_FILES:
                found[p.name] = p

        missing = [name for name in REQUIRED_FILES if name not in found]
        if missing:
            print(f"[sqlite3] ERROR: archive missing expected files: {missing}", file=sys.stderr)
            return 1

        src_dir.mkdir(parents=True, exist_ok=True)
        for name, src_file in found.items():
            shutil.copy2(src_file, src_dir / name)

        print(f"  [sqlite3] VERIFIED {manifest['SQLITE3_VERSION']} -> {src_dir}")
        return 0
    finally:
        shutil.rmtree(tmp_dir, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
