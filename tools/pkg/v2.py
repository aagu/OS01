#!/usr/bin/env python3
"""ospkg v2 package / index / release format helpers (host side).

This module owns the canonical on-disk format shared by the repository
builder (scripts/mk_pkg_repo.py), the image compositor (tools/pkg/compose.py),
the host tests and the v2 fixtures consumed by the guest-side C tests:

* A package is a deterministic compressed POSIX ustar archive containing
  exactly three kinds of regular-file members: PKGINFO, MANIFEST and
  rootfs/<path> payload files.  Tar symlinks/hardlinks/directories are
  rejected by the parser.
* INDEX.v2 is a strict LF-only TSV index whose columns bind package identity,
  size, compressed object digest, dependencies, conflicts and the manifest
  digest.
* release.json describes one local snapshot (format 2, channel local) and
  binds INDEX.v2 by digest.
"""

from __future__ import annotations

import gzip
import hashlib
import io
import json
import re
import shutil
import subprocess
import sys
import tarfile
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.pkg._common import (  # noqa: E402
    canonical_json_bytes,
    sha256_bytes,
    sha256_file,
)

COMPRESSION_EXT = {
    "zstd": ".tar.zst",
    "lz4": ".tar.lz4",
    "gzip": ".tar.gz",
}
COMPRESSIONS = ("zstd", "lz4", "gzip")

SHA_RE = re.compile(r"^[0-9a-f]{64}$")
NAME_RE = re.compile(r"^[a-z0-9][a-z0-9+._-]{0,63}$")
VERSION_RE = re.compile(r"^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)(?:-rc([1-9][0-9]*))?$")
TOKEN_RE = re.compile(r"^[A-Za-z0-9_.+:/=-]+$")
MODE_RE = re.compile(r"^[0-7]{3,4}$")
DOMAINS = ("runtime", "host", "tool", "sdk")
TYPES = ("lib", "user", "config", "kernel", "boot")
INDEX_COLUMNS = [
    "name", "version", "revision", "domain", "arch", "platform", "abi",
    "type", "size", "sha256", "filename", "deps", "conflicts",
    "manifest_sha256",
]
ARCS = ("x86_64", "aarch64", "any")
PLATFORMS = ("any",)
PKGINFO_KEYS = [
    "pkg_format", "domain", "name", "version", "revision", "arch",
    "platform", "abi", "type", "reboot_required", "deps", "conflicts",
    "description", "manifest_sha256", "protected", "test_only", "license",
    "license_files", "config_files", "instance_dirs", "services",
    "startup", "applets",
]
PKGINFO_OPTIONAL_KEYS = ("replaces",)
LIST_KEYS = (
    "license_files", "config_files", "instance_dirs", "services",
    "startup", "applets",
)
CONTROL_RE = re.compile(r"[\x00-\x1f\x7f]")


class V2Error(RuntimeError):
    pass


class FormatError(V2Error):
    pass


class DigestError(V2Error):
    pass


class MissingOutputError(V2Error):
    pass


# ── compression ────────────────────────────────────────────────────────────

def _find_compressor(compressor: Path | None, build_dir: Path | None) -> Path | None:
    if compressor and Path(compressor).is_file():
        return Path(compressor)
    if build_dir:
        cand = Path(build_dir) / "host-tools" / "ospkg-compress"
        if cand.is_file():
            return cand
    return None


def compress_tar_bytes(
    raw_tar: bytes,
    compression: str,
    compressor: Path | None = None,
    build_dir: Path | None = None,
) -> bytes:
    if compression == "gzip":
        gz_buf = io.BytesIO()
        with gzip.GzipFile(filename="", mode="wb", fileobj=gz_buf, mtime=0) as gf:
            gf.write(raw_tar)
        return gz_buf.getvalue()
    if compression not in ("zstd", "lz4"):
        raise FormatError(f"unsupported compression: {compression}")
    helper = _find_compressor(compressor, build_dir)
    if helper is not None:
        res = subprocess.run(
            [str(helper), compression],
            input=raw_tar,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            check=False,
        )
        if res.returncode != 0:
            raise FormatError(
                f"{helper} {compression} failed (rc={res.returncode}): "
                f"{res.stderr.decode('utf-8', errors='replace')}"
            )
        return res.stdout
    if compression == "zstd" and shutil.which("zstd"):
        res = subprocess.run(
            ["zstd", "-q", "-c", "-3", "--check"],
            input=raw_tar,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            check=True,
        )
        return res.stdout
    if compression == "lz4" and shutil.which("lz4"):
        res = subprocess.run(
            ["lz4", "-q", "-c", "--content-checksum"],
            input=raw_tar,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            check=True,
        )
        return res.stdout
    raise FormatError(
        f"no {compression} compressor found (build 'make ospkg-compress' or pass --compressor)"
    )


def decompress_tar_bytes(
    data: bytes,
    compressor: Path | None = None,
    build_dir: Path | None = None,
) -> bytes:
    if len(data) >= 2 and data[:2] == b"\x1f\x8b":
        try:
            return gzip.decompress(data)
        except OSError as exc:
            raise FormatError(f"invalid gzip package stream: {exc}") from exc
    codec = None
    if len(data) >= 4 and data[:4] == b"\x28\xb5\x2f\xfd":
        codec = "zstd"
    elif len(data) >= 4 and data[:4] == b"\x04\x22\x4d\x18":
        codec = "lz4"
    if codec is None:
        raise FormatError("unrecognized package compression magic")
    if codec == "zstd":
        try:
            from compression import zstd as _zstd  # type: ignore
            try:
                return _zstd.decompress(data)
            except Exception:
                pass
        except ImportError:
            pass
    helper = _find_compressor(compressor, build_dir)
    if helper is not None:
        res = subprocess.run(
            [str(helper), codec, "-d"],
            input=data,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            check=False,
        )
        if res.returncode == 0:
            return res.stdout
    if shutil.which(codec):
        res = subprocess.run(
            [codec, "-q", "-d", "-c"],
            input=data,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            check=False,
        )
        if res.returncode == 0:
            return res.stdout
    raise FormatError(f"cannot decompress {codec} package stream")


# ── validation helpers ─────────────────────────────────────────────────────

def validate_name(value: Any, field: str = "name") -> str:
    if not isinstance(value, str) or not NAME_RE.fullmatch(value):
        raise FormatError(f"{field}: invalid name {value!r}")
    return value


def validate_version(value: Any, field: str = "version") -> str:
    if isinstance(value, str) and VERSION_RE.fullmatch(value):
        return value
    raise FormatError(f"{field}: invalid version {value!r}")


def validate_sha(value: Any, field: str) -> str:
    if not isinstance(value, str) or not SHA_RE.fullmatch(value):
        raise FormatError(f"{field}: invalid sha256 digest {value!r}")
    return value


def validate_abs_path(value: Any, field: str = "path") -> str:
    if not isinstance(value, str) or not value.startswith("/") or len(value) < 2:
        raise FormatError(f"{field}: not an absolute path: {value!r}")
    if CONTROL_RE.search(value) or "\\" in value or "\t" in value:
        raise FormatError(f"{field}: path contains a forbidden character: {value!r}")
    if value.endswith("/"):
        raise FormatError(f"{field}: path has a trailing slash: {value!r}")
    parts = value.split("/")[1:]
    if any(part in ("", ".", "..") for part in parts):
        raise FormatError(f"{field}: non-canonical path {value!r}")
    return value


def parse_mode(value: Any, field: str = "mode") -> int:
    if isinstance(value, int):
        if value < 0 or value > 0o7777:
            raise FormatError(f"{field}: invalid mode {value!r}")
        return value
    if not isinstance(value, str) or not MODE_RE.fullmatch(value):
        raise FormatError(f"{field}: invalid mode {value!r}")
    return int(value, 8)


def format_mode(value: int | str) -> str:
    mode = parse_mode(value, "mode")
    return f"{mode:04o}"


def parse_version_tuple(value: str) -> tuple[int, int, int, int, int]:
    m = VERSION_RE.fullmatch(value) if isinstance(value, str) else None
    if not m:
        raise FormatError(f"invalid version {value!r}")
    major, minor, patch = (int(m.group(i)) for i in (1, 2, 3))
    rc = m.group(4)
    # release (no rc) sorts after any rc of the same numeric version
    return (major, minor, patch, 1 if rc is None else 0, int(rc) if rc is not None else 0)


def compare_versions(a: str, b: str) -> int:
    ta, tb = parse_version_tuple(a), parse_version_tuple(b)
    return (ta > tb) - (ta < tb)


def format_dep_token(token: str) -> str:
    if not isinstance(token, str) or not token:
        raise FormatError(f"empty dependency token")
    if CONTROL_RE.search(token) or any(c in token for c in ",; \t"):
        raise FormatError(f"invalid dependency token {token!r}")
    m = re.fullmatch(r"([a-z0-9][a-z0-9+._-]{0,63})(?:>=|=)(.+)", token)
    if m:
        validate_name(m.group(1), "dependency name")
        validate_version(m.group(2), "dependency version")
        return token
    if re.fullmatch(r"[a-z0-9][a-z0-9+._-]{0,63}", token):
        return validate_name(token, "dependency name")
    raise FormatError(f"invalid dependency constraint {token!r}")


def parse_dep_token(token: str) -> tuple[str, str | None, str | None]:
    """Return (name, operator, version)."""
    token = format_dep_token(token)
    m = re.fullmatch(r"([a-z0-9][a-z0-9+._-]{0,63})(>=|=)(.+)", token)
    if m:
        return m.group(1), m.group(2), m.group(3)
    return token, None, None


def dep_satisfied(version: str, op: str | None, wanted: str | None) -> bool:
    if op is None:
        return True
    if op == "=":
        return version == wanted
    if op == ">=":
        return compare_versions(version, str(wanted)) >= 0
    return False


def _format_list(values: list[str], field: str) -> str:
    if not values:
        return "-"
    for value in values:
        if not isinstance(value, str) or not value:
            raise FormatError(f"{field}: empty list entry")
        if CONTROL_RE.search(value) or "," in value or "\t" in value:
            raise FormatError(f"{field}: list entry contains a forbidden character: {value!r}")
    return ",".join(values)


def _parse_list(value: str, field: str) -> list[str]:
    if value == "-":
        return []
    if value == "":
        raise FormatError(f"{field}: empty list value")
    parts = value.split(",")
    if any(not p for p in parts):
        raise FormatError(f"{field}: empty list entry in {value!r}")
    for part in parts:
        if CONTROL_RE.search(part):
            raise FormatError(f"{field}: invalid control character")
    return parts


# ── MANIFEST / PKGINFO ─────────────────────────────────────────────────────

def build_manifest_bytes(
    files: list[dict[str, Any]], links: list[dict[str, Any]]
) -> bytes:
    rows: dict[str, str] = {}
    for entry in files:
        path = validate_abs_path(entry["path"], "manifest file path")
        if path in rows:
            raise FormatError(f"duplicate manifest path {path}")
        mode = parse_mode(entry["mode"], f"mode for {path}")
        data = entry["data"]
        if not isinstance(data, (bytes, bytearray)):
            raise FormatError(f"file {path} payload must be bytes")
        sha = validate_sha(entry.get("sha256") or sha256_bytes(bytes(data)), f"sha for {path}")
        if sha != sha256_bytes(bytes(data)):
            raise FormatError(f"file {path} sha256 does not match payload")
        size = int(entry.get("size", len(data)))
        if size != len(data):
            raise FormatError(f"file {path} size does not match payload")
        rows[path] = f"file\t{path}\t{format_mode(mode)}\t{size}\t{sha}"
    for entry in links:
        path = validate_abs_path(entry["path"], "manifest link path")
        if path in rows:
            raise FormatError(f"duplicate manifest path {path}")
        target = entry.get("target")
        if not isinstance(target, str) or not target:
            raise FormatError(f"symlink {path} missing target")
        if CONTROL_RE.search(target) or "\t" in target or "\\" in target:
            raise FormatError(f"symlink {path} target contains a forbidden character")
        if target.startswith("/"):
            raise FormatError(f"symlink {path} target {target!r} must be relative")
        parts = target.split("/")
        if any(part in ("", ".") for part in parts):
            raise FormatError(f"symlink {path} target {target!r} is not canonical")
        rows[path] = f"symlink\t{path}\t{target}"
    ordered = [rows[p] for p in sorted(rows)]
    return ("\n".join(ordered) + ("\n" if ordered else "")).encode("utf-8")


def parse_manifest_bytes(data: bytes) -> list[dict[str, Any]]:
    if b"\x00" in data:
        raise FormatError("MANIFEST contains NUL byte")
    if b"\r" in data:
        raise FormatError("MANIFEST must use LF line endings")
    try:
        text = data.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise FormatError(f"MANIFEST is not valid UTF-8: {exc}") from exc
    entries: list[dict[str, Any]] = []
    seen: set[str] = set()
    for lineno, line in enumerate(text.splitlines(), 1):
        if not line:
            continue
        fields = line.split("\t")
        kind = fields[0]
        if kind == "file":
            if len(fields) != 5:
                raise FormatError(f"MANIFEST line {lineno}: expected 5 file columns")
            _, path, mode_s, size_s, sha = fields
            validate_abs_path(path, f"MANIFEST line {lineno} path")
            if path in seen:
                raise FormatError(f"MANIFEST duplicate path {path}")
            seen.add(path)
            mode = parse_mode(mode_s, f"MANIFEST mode for {path}")
            if not size_s.isdigit():
                raise FormatError(f"MANIFEST line {lineno}: invalid size {size_s!r}")
            validate_sha(sha, f"MANIFEST sha for {path}")
            entries.append(
                {"kind": "file", "path": path, "mode": mode, "size": int(size_s),
                 "sha256": sha}
            )
        elif kind == "symlink":
            if len(fields) != 3:
                raise FormatError(f"MANIFEST line {lineno}: expected 3 symlink columns")
            _, path, target = fields
            validate_abs_path(path, f"MANIFEST line {lineno} path")
            if path in seen:
                raise FormatError(f"MANIFEST duplicate path {path}")
            seen.add(path)
            if not target or target.startswith("/") or CONTROL_RE.search(target) or "\\" in target:
                raise FormatError(f"MANIFEST symlink {path} has invalid target {target!r}")
            parts = target.split("/")
            if any(part in ("", ".") for part in parts):
                raise FormatError(f"MANIFEST symlink {path} target {target!r} is not canonical")
            entries.append({"kind": "symlink", "path": path, "target": target})
        else:
            raise FormatError(f"MANIFEST line {lineno}: unknown row kind {kind!r}")
    return entries


def canonical_pkginfo(pkg: dict[str, Any], manifest_sha: str) -> dict[str, str]:
    name = validate_name(pkg.get("name"))
    version = validate_version(pkg.get("version"))
    revision = pkg.get("revision")
    if not isinstance(revision, int) or isinstance(revision, bool) or revision <= 0:
        raise FormatError(f"package {name}: invalid revision {revision!r}")
    domain = pkg.get("domain", "runtime")
    if domain not in DOMAINS:
        raise FormatError(f"package {name}: invalid domain {domain!r}")
    arch = pkg.get("arch", "any")
    if arch not in ARCS:
        raise FormatError(f"package {name}: invalid arch {arch!r}")
    platform = pkg.get("platform", "any")
    if not isinstance(platform, str) or not re.fullmatch(r"[a-z0-9][a-z0-9_-]{0,31}", platform):
        raise FormatError(f"package {name}: invalid platform {platform!r}")
    abi = pkg.get("abi", "any")
    if not isinstance(abi, str) or not re.fullmatch(r"[a-z0-9][a-z0-9_-]{0,31}", abi):
        raise FormatError(f"package {name}: invalid abi {abi!r}")
    type_ = pkg.get("type", "user")
    if type_ not in TYPES:
        raise FormatError(f"package {name}: invalid type {type_!r}")
    description = pkg.get("description", "")
    if not isinstance(description, str) or CONTROL_RE.search(description):
        raise FormatError(f"package {name}: invalid description")
    license_ = pkg.get("license", "")
    if not isinstance(license_, str) or not license_.strip() or CONTROL_RE.search(license_) or "," in license_:
        raise FormatError(f"package {name}: missing/invalid license")
    deps = [format_dep_token(x) for x in pkg.get("deps", [])]
    conflicts = [format_dep_token(x) for x in pkg.get("conflicts", [])]
    raw_replaces = pkg.get("replaces", [])
    if not isinstance(raw_replaces, list):
        raise FormatError(f"package {name}: replaces must be a list")
    replaces: list[str] = []
    seen_replaces: set[str] = set()
    for item in raw_replaces:
        rname = validate_name(item, f"{name}.replaces")
        if rname == name:
            raise FormatError(f"package {name}: replaces must not contain itself")
        if rname in seen_replaces:
            raise FormatError(f"package {name}: duplicate replaces entry {rname!r}")
        seen_replaces.add(rname)
        replaces.append(rname)
    def bool01(key: str) -> str:
        val = pkg.get(key, False)
        if isinstance(val, bool):
            return "1" if val else "0"
        if val in (0, 1, "0", "1"):
            return "1" if str(val) == "1" else "0"
        raise FormatError(f"package {name}: {key} must be boolean")
    fields = {
        "pkg_format": "2",
        "domain": domain,
        "name": name,
        "version": version,
        "revision": str(revision),
        "arch": arch,
        "platform": platform,
        "abi": abi,
        "type": type_,
        "reboot_required": bool01("reboot_required"),
        "deps": ",".join(deps) if deps else "-",
        "conflicts": ",".join(conflicts) if conflicts else "-",
        "description": description,
        "manifest_sha256": validate_sha(manifest_sha, "manifest_sha256"),
        "protected": bool01("protected"),
        "test_only": bool01("test_only"),
        "license": license_,
        "license_files": _format_list(list(pkg.get("license_files", [])), "license_files"),
        "config_files": _format_list(list(pkg.get("config_files", [])), "config_files"),
        "instance_dirs": _format_list(list(pkg.get("instance_dirs", [])), "instance_dirs"),
        "services": _format_list(list(pkg.get("services", [])), "services"),
        "startup": _format_list(list(pkg.get("startup", [])), "startup"),
        "applets": _format_list(list(pkg.get("applets", [])), "applets"),
    }
    for path_key in ("license_files", "config_files", "instance_dirs"):
        if fields[path_key] != "-":
            for p in _parse_list(fields[path_key], path_key):
                validate_abs_path(p, f"{name}.{path_key}")
    for token in _parse_list(fields["applets"], "applets"):
        if not re.fullmatch(r"[A-Za-z0-9_.+\[\]-]{1,64}", token):
            raise FormatError(f"package {name}: invalid applet name {token!r}")
    for service in _parse_list(fields["services"], "services"):
        if "=" not in service:
            raise FormatError(f"package {name}: service {service!r} must be name=/path")
    for item in _parse_list(fields["startup"], "startup"):
        if item.count(":") < 2 or item.startswith(":"):
            raise FormatError(f"package {name}: startup entry {item!r} must be id:action:command")
    if replaces:
        fields["replaces"] = ",".join(replaces)
    return fields


def render_pkginfo(fields: dict[str, str]) -> bytes:
    lines = []
    for key in PKGINFO_KEYS:
        if key not in fields:
            raise FormatError(f"missing PKGINFO field {key}")
        value = fields[key]
        if CONTROL_RE.search(value) or "\t" in value:
            raise FormatError(f"PKGINFO field {key} contains a forbidden character")
        lines.append(f"{key}={value}")
    for key in PKGINFO_OPTIONAL_KEYS:
        if key in fields:
            value = fields[key]
            if value in ("", "-"):
                continue
            if CONTROL_RE.search(value) or "\t" in value:
                raise FormatError(f"PKGINFO field {key} contains a forbidden character")
            lines.append(f"{key}={value}")
    data = ("\n".join(lines) + "\n").encode("utf-8")
    if len(data) > 8192:
        raise FormatError("PKGINFO exceeds 8192 bytes")
    return data


def parse_pkginfo_bytes(data: bytes) -> dict[str, str]:
    if len(data) > 8192:
        raise FormatError("PKGINFO exceeds 8192 bytes")
    if b"\x00" in data or b"\r" in data:
        raise FormatError("PKGINFO contains NUL or CR")
    try:
        text = data.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise FormatError(f"PKGINFO is not valid UTF-8: {exc}") from exc
    fields: dict[str, str] = {}
    for lineno, line in enumerate(text.splitlines(), 1):
        if not line:
            continue
        if "=" not in line:
            raise FormatError(f"PKGINFO line {lineno}: missing '='")
        key, value = line.split("=", 1)
        if key not in PKGINFO_KEYS and key not in PKGINFO_OPTIONAL_KEYS:
            raise FormatError(f"PKGINFO line {lineno}: unknown key {key!r}")
        if key in fields:
            raise FormatError(f"PKGINFO duplicate key {key!r}")
        if CONTROL_RE.search(value) or "\t" in value:
            raise FormatError(f"PKGINFO field {key} contains a forbidden character")
        fields[key] = value
    missing = [k for k in PKGINFO_KEYS if k not in fields]
    if missing:
        raise FormatError(f"PKGINFO missing fields: {', '.join(missing)}")
    if fields["pkg_format"] != "2":
        raise FormatError(f"PKGINFO pkg_format must be 2, got {fields['pkg_format']!r}")
    # normalize/validate using canonical_pkginfo
    pkg = {
        "name": fields["name"],
        "version": fields["version"],
        "revision": int(fields["revision"]) if fields["revision"].isdigit() else 0,
        "domain": fields["domain"],
        "arch": fields["arch"],
        "platform": fields["platform"],
        "abi": fields["abi"],
        "type": fields["type"],
        "reboot_required": fields["reboot_required"],
        "deps": [] if fields["deps"] == "-" else fields["deps"].split(","),
        "conflicts": [] if fields["conflicts"] == "-" else fields["conflicts"].split(","),
        "replaces": [] if fields.get("replaces", "-") in ("", "-") else fields["replaces"].split(","),
        "description": fields["description"],
        "protected": fields["protected"],
        "test_only": fields["test_only"],
        "license": fields["license"],
        "license_files": [] if fields["license_files"] == "-" else fields["license_files"].split(","),
        "config_files": [] if fields["config_files"] == "-" else fields["config_files"].split(","),
        "instance_dirs": [] if fields["instance_dirs"] == "-" else fields["instance_dirs"].split(","),
        "services": [] if fields["services"] == "-" else fields["services"].split(","),
        "startup": [] if fields["startup"] == "-" else fields["startup"].split(","),
        "applets": [] if fields["applets"] == "-" else fields["applets"].split(","),
    }
    canonical = canonical_pkginfo(pkg, fields["manifest_sha256"])
    for key in ("reboot_required", "protected", "test_only"):
        if fields[key] not in ("0", "1"):
            raise FormatError(f"PKGINFO {key} must be 0 or 1")
    if canonical != fields:
        # report the first differing field for diagnostics
        for key in [*PKGINFO_KEYS, *PKGINFO_OPTIONAL_KEYS]:
            if canonical.get(key) != fields.get(key):
                raise FormatError(
                    f"PKGINFO field {key} is not canonical: {fields.get(key)!r} != {canonical.get(key)!r}"
                )
    return fields


# ── package build / verify ─────────────────────────────────────────────────

def build_package_archive(
    pkg: dict[str, Any],
    files: list[tuple[str, bytes, str | int]] | list[dict[str, Any]],
    links: list[tuple[str, str]] | list[dict[str, Any]],
    compression: str = "gzip",
    compressor: Path | None = None,
    build_dir: Path | None = None,
) -> tuple[bytes, dict[str, Any]]:
    """Build a deterministic compressed package archive.

    Returns (archive_bytes, index_record).  files entries are
    (abs_path, bytes, mode) tuples or dicts; links entries are
    (abs_path, target) tuples or dicts.
    """
    norm_files: list[dict[str, Any]] = []
    for item in files:
        if isinstance(item, dict):
            path = validate_abs_path(item["path"], "package file path")
            data = bytes(item["data"])
            mode = parse_mode(item["mode"], f"mode for {path}")
        else:
            path, data, mode_s = item
            path = validate_abs_path(path, "package file path")
            data = bytes(data)
            mode = parse_mode(mode_s, f"mode for {path}")
        norm_files.append({"path": path, "data": data, "mode": mode,
                           "size": len(data), "sha256": sha256_bytes(data)})
    norm_links: list[dict[str, Any]] = []
    for item in links:
        if isinstance(item, dict):
            path = validate_abs_path(item["path"], "package link path")
            target = item["target"]
        else:
            path, target = item
            path = validate_abs_path(path, "package link path")
        norm_links.append({"path": path, "target": target})
    manifest = build_manifest_bytes(norm_files, norm_links)
    manifest_sha = sha256_bytes(manifest)
    fields = canonical_pkginfo(pkg, manifest_sha)
    pkginfo = render_pkginfo(fields)
    tar_buf = io.BytesIO()
    with tarfile.open(fileobj=tar_buf, mode="w", format=tarfile.USTAR_FORMAT) as tf:
        for name, data, mode in (
            ("PKGINFO", pkginfo, 0o644),
            ("MANIFEST", manifest, 0o644),
        ):
            ti = tarfile.TarInfo(name=name)
            ti.size = len(data)
            ti.mode = mode
            ti.uid = 0
            ti.gid = 0
            ti.mtime = 0
            tf.addfile(ti, io.BytesIO(data))
        for entry in sorted(norm_files, key=lambda e: e["path"]):
            name = "rootfs/" + entry["path"].lstrip("/")
            ti = tarfile.TarInfo(name=name)
            ti.size = entry["size"]
            ti.mode = entry["mode"]
            ti.uid = 0
            ti.gid = 0
            ti.mtime = 0
            tf.addfile(ti, io.BytesIO(entry["data"]))
    archive = compress_tar_bytes(
        tar_buf.getvalue(), compression, compressor=compressor, build_dir=build_dir
    )
    record = {
        "name": fields["name"],
        "version": fields["version"],
        "revision": int(fields["revision"]),
        "domain": fields["domain"],
        "arch": fields["arch"],
        "platform": fields["platform"],
        "abi": fields["abi"],
        "type": fields["type"],
        "size": len(archive),
        "sha256": sha256_bytes(archive),
        "filename": f"objects/sha256/{sha256_bytes(archive)}",
        "deps": fields["deps"],
        "conflicts": fields["conflicts"],
        "manifest_sha256": manifest_sha,
    }
    return archive, record


def verify_package_object(
    archive_bytes: bytes,
    record: dict[str, Any],
    *,
    compressor: Path | None = None,
    build_dir: Path | None = None,
) -> dict[str, Any]:
    """Verify a package object against its INDEX.v2 record.

    Returns a dict with pkginfo fields, files (with bytes), links and parsed
    manifest entries.
    """
    expected_sha = validate_sha(record.get("sha256"), "index sha256")
    actual_sha = sha256_bytes(archive_bytes)
    if actual_sha != expected_sha:
        raise DigestError(
            f"package object digest mismatch for {record.get('name')}: "
            f"expected {expected_sha}, got {actual_sha}"
        )
    if len(archive_bytes) != int(record.get("size", -1)):
        raise DigestError(
            f"package object size mismatch for {record.get('name')}: "
            f"expected {record.get('size')}, got {len(archive_bytes)}"
        )
    raw = decompress_tar_bytes(archive_bytes, compressor=compressor, build_dir=build_dir)
    members: dict[str, bytes] = {}
    try:
        with tarfile.open(fileobj=io.BytesIO(raw), mode="r:") as tf:
            for member in tf.getmembers():
                if not member.isreg():
                    raise FormatError(
                        f"package {record.get('name')}: non-regular tar member {member.name!r}"
                    )
                name = member.name
                if (
                    not name
                    or name.startswith("/")
                    or "\\" in name
                    or CONTROL_RE.search(name)
                    or any(part in ("", ".", "..") for part in name.split("/"))
                ):
                    raise FormatError(
                        f"package {record.get('name')}: invalid tar member name {name!r}"
                    )
                if name in members:
                    raise FormatError(
                        f"package {record.get('name')}: duplicate tar member {name!r}"
                    )
                if name not in ("PKGINFO", "MANIFEST") and not name.startswith("rootfs/"):
                    raise FormatError(
                        f"package {record.get('name')}: unexpected tar member {name!r}"
                    )
                extracted = tf.extractfile(member)
                if extracted is None:
                    raise FormatError(f"package {record.get('name')}: cannot read {name}")
                members[name] = extracted.read()
    except tarfile.TarError as exc:
        raise FormatError(f"package {record.get('name')}: invalid ustar archive: {exc}") from exc
    if "PKGINFO" not in members or "MANIFEST" not in members:
        raise FormatError(f"package {record.get('name')}: missing PKGINFO or MANIFEST")
    pkginfo = parse_pkginfo_bytes(members["PKGINFO"])
    for key, column in (
        ("name", "name"), ("version", "version"), ("domain", "domain"),
        ("arch", "arch"), ("platform", "platform"), ("abi", "abi"),
        ("type", "type"), ("deps", "deps"), ("conflicts", "conflicts"),
        ("manifest_sha256", "manifest_sha256"),
    ):
        expected = record.get(column)
        if key in ("deps", "conflicts"):
            expected = expected if expected else "-"
        if key == "revision":
            expected = str(expected)
        if pkginfo[key] != (str(expected) if key in ("revision",) else expected):
            raise FormatError(
                f"package {record.get('name')}: PKGINFO {key}={pkginfo[key]!r} "
                f"does not match INDEX.v2 {column}={expected!r}"
            )
    if str(pkginfo["revision"]) != str(record.get("revision")):
        raise FormatError(
            f"package {record.get('name')}: revision mismatch "
            f"{pkginfo['revision']} != {record.get('revision')}"
        )
    manifest = members["MANIFEST"]
    manifest_sha = sha256_bytes(manifest)
    if manifest_sha != pkginfo["manifest_sha256"] or manifest_sha != record.get("manifest_sha256"):
        raise DigestError(
            f"package {record.get('name')}: MANIFEST digest mismatch "
            f"(actual {manifest_sha}, index {record.get('manifest_sha256')})"
        )
    entries = parse_manifest_bytes(manifest)
    file_entries = []
    link_entries = []
    payload_names = {n for n in members if n.startswith("rootfs/")}
    expected_payload: set[str] = set()
    for entry in entries:
        if entry["kind"] == "file":
            member_name = "rootfs/" + entry["path"].lstrip("/")
            expected_payload.add(member_name)
            if member_name not in members:
                raise FormatError(
                    f"package {record.get('name')}: payload missing for {entry['path']}"
                )
            data = members[member_name]
            if len(data) != entry["size"]:
                raise FormatError(
                    f"package {record.get('name')}: size mismatch for {entry['path']}: "
                    f"manifest {entry['size']}, payload {len(data)}"
                )
            actual = sha256_bytes(data)
            if actual != entry["sha256"]:
                raise DigestError(
                    f"package {record.get('name')}: payload digest mismatch for "
                    f"{entry['path']}: manifest {entry['sha256']}, payload {actual}"
                )
            file_entries.append({**entry, "data": data})
        else:
            link_entries.append(dict(entry))
    if payload_names != expected_payload:
        extra = sorted(payload_names - expected_payload)
        missing = sorted(expected_payload - payload_names)
        raise FormatError(
            f"package {record.get('name')}: payload/manifest mismatch "
            f"(missing={missing}, extra={extra})"
        )
    return {
        "pkginfo": pkginfo,
        "files": file_entries,
        "links": link_entries,
        "manifest": entries,
        "record": dict(record),
    }


# ── INDEX.v2 / release.json ────────────────────────────────────────────────

def _index_meta_line(meta: dict[str, str]) -> str:
    keys = ("format", "snapshot", "channel", "target", "arch", "platform", "abi")
    parts = []
    for key in keys:
        val = meta.get(key)
        if not isinstance(val, str) or not val or CONTROL_RE.search(val) or " " in val or "\t" in val:
            raise FormatError(f"index meta {key}: invalid value {val!r}")
        parts.append(f"{key}={val}")
    return "# " + " ".join(parts)


def write_index_v2(records: list[dict[str, Any]], meta: dict[str, str]) -> bytes:
    if meta.get("format") != "2":
        raise FormatError("INDEX.v2 meta format must be 2")
    lines = ["# ospkg-index-v2", _index_meta_line(meta)]
    ordered = sorted(records, key=lambda r: (r["name"], r["version"], int(r["revision"])))
    seen_identity: set[tuple] = set()
    for rec in ordered:
        validate_name(rec.get("name"))
        validate_version(rec.get("version"))
        revision = rec.get("revision")
        if not isinstance(revision, int) or isinstance(revision, bool) or revision <= 0:
            raise FormatError(f"index record {rec.get('name')}: bad revision")
        if rec.get("domain") not in DOMAINS:
            raise FormatError(f"index record {rec.get('name')}: bad domain")
        if rec.get("arch") not in ARCS:
            raise FormatError(f"index record {rec.get('name')}: bad arch")
        if rec.get("type") not in TYPES:
            raise FormatError(f"index record {rec.get('name')}: bad type")
        validate_sha(rec.get("sha256"), "sha256")
        validate_sha(rec.get("manifest_sha256"), "manifest_sha256")
        size = rec.get("size")
        if not isinstance(size, int) or size < 0:
            raise FormatError(f"index record {rec.get('name')}: bad size")
        digest = rec["sha256"]
        filename = rec.get("filename") or f"objects/sha256/{digest}"
        if filename != f"objects/sha256/{digest}":
            raise FormatError(f"index record {rec.get('name')}: filename must be objects/sha256/<digest>")
        deps = rec.get("deps") or "-"
        conflicts = rec.get("conflicts") or "-"
        if deps != "-":
            for tok in deps.split(","):
                format_dep_token(tok)
        if conflicts != "-":
            for tok in conflicts.split(","):
                format_dep_token(tok)
        ident = (rec["domain"], rec["name"], rec["version"], revision,
                 rec["arch"], rec.get("platform"), rec.get("abi"))
        if ident in seen_identity:
            raise FormatError(f"INDEX.v2 duplicate package identity {ident}")
        seen_identity.add(ident)
        row = [
            rec["name"], rec["version"], str(revision), rec["domain"],
            rec["arch"], rec["platform"], rec["abi"], rec["type"], str(size),
            digest, filename, deps, conflicts, rec["manifest_sha256"],
        ]
        for field in row:
            if not isinstance(field, str) or CONTROL_RE.search(field) or "\t" in field:
                raise FormatError(f"INDEX.v2 invalid field {field!r}")
        lines.append("\t".join(row))
    return ("\n".join(lines) + "\n").encode("utf-8")


def parse_index_v2(data: bytes) -> tuple[dict[str, str], list[dict[str, Any]]]:
    if b"\x00" in data or b"\r" in data:
        raise FormatError("INDEX.v2 must be LF-only and contain no NUL")
    try:
        text = data.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise FormatError(f"INDEX.v2 is not valid UTF-8: {exc}") from exc
    lines = text.splitlines()
    if not lines or lines[0] != "# ospkg-index-v2":
        raise FormatError("INDEX.v2 missing '# ospkg-index-v2' header")
    if len(lines) < 2 or not lines[1].startswith("# "):
        raise FormatError("INDEX.v2 missing metadata line")
    meta: dict[str, str] = {}
    for token in lines[1][2:].split(" "):
        if "=" not in token:
            raise FormatError(f"INDEX.v2 invalid metadata token {token!r}")
        key, value = token.split("=", 1)
        if key in meta:
            raise FormatError(f"INDEX.v2 duplicate metadata key {key}")
        meta[key] = value
    for key in ("format", "snapshot", "channel", "target", "arch", "platform", "abi"):
        if key not in meta:
            raise FormatError(f"INDEX.v2 metadata missing {key}")
    if meta["format"] != "2":
        raise FormatError("INDEX.v2 format must be 2")
    records: list[dict[str, Any]] = []
    seen_identity: set[tuple] = set()
    for lineno, line in enumerate(lines[2:], 3):
        if not line:
            continue
        if line.startswith("#"):
            raise FormatError(f"INDEX.v2 unexpected comment line {lineno}")
        fields = line.split("\t")
        if len(fields) != len(INDEX_COLUMNS):
            raise FormatError(
                f"INDEX.v2 line {lineno}: expected {len(INDEX_COLUMNS)} columns, got {len(fields)}"
            )
        row = dict(zip(INDEX_COLUMNS, fields))
        validate_name(row["name"])
        validate_version(row["version"])
        if not row["revision"].isdigit() or int(row["revision"]) <= 0:
            raise FormatError(f"INDEX.v2 line {lineno}: bad revision")
        row["revision"] = int(row["revision"])
        if row["domain"] not in DOMAINS:
            raise FormatError(f"INDEX.v2 line {lineno}: bad domain {row['domain']!r}")
        if row["arch"] not in ARCS:
            raise FormatError(f"INDEX.v2 line {lineno}: bad arch {row['arch']!r}")
        if row["type"] not in TYPES:
            raise FormatError(f"INDEX.v2 line {lineno}: bad type {row['type']!r}")
        if not row["size"].isdigit():
            raise FormatError(f"INDEX.v2 line {lineno}: bad size")
        row["size"] = int(row["size"])
        validate_sha(row["sha256"], f"INDEX.v2 line {lineno} sha256")
        validate_sha(row["manifest_sha256"], f"INDEX.v2 line {lineno} manifest_sha256")
        if row["filename"] != f"objects/sha256/{row['sha256']}":
            raise FormatError(f"INDEX.v2 line {lineno}: invalid filename {row['filename']!r}")
        if row["deps"] != "-":
            for tok in row["deps"].split(","):
                format_dep_token(tok)
        if row["conflicts"] != "-":
            for tok in row["conflicts"].split(","):
                format_dep_token(tok)
        ident = (row["domain"], row["name"], row["version"], row["revision"],
                 row["arch"], row["platform"], row["abi"])
        if ident in seen_identity:
            raise FormatError(f"INDEX.v2 duplicate identity {ident}")
        seen_identity.add(ident)
        records.append(row)
    return meta, records


def write_release(
    output_dir: Path, *, index_bytes: bytes, meta: dict[str, str]
) -> dict[str, Any]:
    release = {
        "format": 2,
        "channel": meta["channel"],
        "snapshot": meta["snapshot"],
        "target": meta["target"],
        "arch": meta["arch"],
        "platform": meta["platform"],
        "abi": meta["abi"],
        "index": "INDEX.v2",
        "index_sha256": sha256_bytes(index_bytes),
    }
    (output_dir / "release.json").write_text(
        json.dumps(release, indent=2, sort_keys=True) + "\n", encoding="utf-8"
    )
    return release


def read_release(repo: Path) -> dict[str, Any]:
    import json

    path = repo / "release.json"
    try:
        with path.open("r", encoding="utf-8") as fp:
            data = json.load(fp)
    except (OSError, ValueError) as exc:
        raise FormatError(f"cannot read {path}: {exc}") from exc
    if not isinstance(data, dict) or data.get("format") != 2:
        raise FormatError(f"{path}: expected release format 2")
    for key in ("channel", "snapshot", "target", "arch", "platform", "abi",
                "index", "index_sha256"):
        if key not in data or not isinstance(data[key], str) or not data[key]:
            raise FormatError(f"{path}: missing/invalid {key}")
    if data["channel"] != "local":
        raise FormatError(f"{path}: unsupported local channel {data['channel']!r}")
    if data["index"] != "INDEX.v2":
        raise FormatError(f"{path}: local release index must be INDEX.v2")
    validate_sha(data["index_sha256"], "release index_sha256")
    return data
