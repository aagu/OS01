"""Shared stdlib-only helpers for tools/pkg/ modules.

Centralizes hashing, canonical JSON serialization, durable atomic writes,
RFC3339 timestamp parsing, store URL resolution, and image-set loading so
that all pkg toolchain modules share identical semantics without circular
dependencies.
"""

from __future__ import annotations

import contextlib
import datetime as dt
import hashlib
import json
import os
import tempfile
from pathlib import Path
from typing import Any


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def canonical_json_bytes(data: Any) -> bytes:
    return json.dumps(
        data, sort_keys=True, separators=(",", ":"), ensure_ascii=False
    ).encode("utf-8")


def fsync_dir(path: Path) -> None:
    flags = os.O_RDONLY
    if hasattr(os, "O_DIRECTORY"):
        flags |= os.O_DIRECTORY
    try:
        fd = os.open(str(path), flags)
    except OSError:
        return
    try:
        os.fsync(fd)
    except OSError:
        pass
    finally:
        os.close(fd)


def atomic_write(path: Path, data: bytes, mode: int = 0o644) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(
        prefix=f".{path.name}.", suffix=".tmp", dir=str(path.parent)
    )
    tmp = Path(tmp_name)
    try:
        with os.fdopen(fd, "wb") as handle:
            handle.write(data)
            handle.flush()
            os.fsync(handle.fileno())
        os.chmod(tmp, mode)
        os.replace(tmp, path)
        fsync_dir(path.parent)
    finally:
        with contextlib.suppress(FileNotFoundError):
            tmp.unlink()


def parse_rfc3339(ts: str) -> dt.datetime:
    if ts.endswith("Z"):
        ts = ts[:-1] + "+00:00"
    return dt.datetime.fromisoformat(ts).astimezone(dt.timezone.utc)


def resolve_store_url(
    policy_path: Path,
    explicit: str | None = None,
    *,
    honor_env: bool = False,
    allow_missing: bool = False,
    error_cls: type[Exception] = ValueError,
) -> str | None:
    if explicit and explicit.strip():
        return explicit.strip().rstrip("/")
    if honor_env:
        if os.environ.get("OS01_PKG_NO_REMOTE") == "1":
            return None
        env_url = os.environ.get("OS01_PKG_STORE_URL", "").strip()
        if env_url:
            return env_url.rstrip("/")
    if not policy_path.is_file():
        if allow_missing:
            return None
        raise error_cls(f"store policy not found: {policy_path}")
    try:
        policy = json.loads(policy_path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        if allow_missing:
            return None
        raise error_cls(f"cannot read store policy {policy_path}: {exc}") from exc
    url = (policy.get("store") or {}).get("url")
    if isinstance(url, str) and url.strip():
        return url.strip().rstrip("/")
    if allow_missing:
        return None
    raise error_cls(f"store.url missing in {policy_path}")


def load_image_set(
    name: str,
    set_dir: str | os.PathLike[str],
    *,
    error_cls: type[Exception] = ValueError,
) -> dict[str, Any]:
    path = Path(set_dir) / f"{name}.json"
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        raise error_cls(f"cannot read image set {path}: {exc}") from exc
    if not isinstance(data, dict):
        raise error_cls(f"image set {path} must be an object")
    roots = data.get("roots")
    if (
        not isinstance(roots, list)
        or not roots
        or any(not isinstance(r, str) or not r for r in roots)
    ):
        raise error_cls(f"image set {name!r} must declare a non-empty roots list")
    if len(set(roots)) != len(roots):
        raise error_cls(f"image set {name!r} has duplicate roots")
    data.setdefault("require_init", True)
    data.setdefault("allow_test_payload", False)
    data.setdefault("command_providers", {})
    if not isinstance(data["require_init"], bool):
        raise error_cls(f"image set {name!r}: require_init must be boolean")
    if not isinstance(data["allow_test_payload"], bool):
        raise error_cls(f"image set {name!r}: allow_test_payload must be boolean")
    if not isinstance(data["command_providers"], dict):
        raise error_cls(f"image set {name!r}: command_providers must be an object")
    return data


def validate_packaging_revision(
    entry: dict[str, Any],
    name: str,
    *,
    forbid_revision: bool = True,
    error_cls: type[Exception] = ValueError,
) -> int:
    """Validate and return the OS01-side packaging_revision offset (>= 0)."""
    if not isinstance(entry, dict):
        raise error_cls(f"external.json: package {name!r} must be an object")
    if forbid_revision and "revision" in entry:
        raise error_cls(
            f"external.json: package {name!r} must not declare 'revision' "
            "(use 'packaging_revision' for OS01-side packaging bumps)"
        )
    pkg_rev = entry.get("packaging_revision", 0)
    if not isinstance(pkg_rev, int) or isinstance(pkg_rev, bool) or pkg_rev < 0:
        raise error_cls(
            f"external.json: package {name!r} has invalid packaging_revision {pkg_rev!r} "
            "(must be a non-negative integer)"
        )
    return pkg_rev


def effective_revision(
    upstream_rev: int,
    packaging_rev: int,
    *,
    error_cls: type[Exception] = ValueError,
) -> int:
    """Compute effective OS01 package revision = upstream_rev + packaging_rev."""
    if not isinstance(upstream_rev, int) or isinstance(upstream_rev, bool) or upstream_rev <= 0:
        raise error_cls(f"invalid upstream revision {upstream_rev!r} (must be positive integer)")
    if not isinstance(packaging_rev, int) or isinstance(packaging_rev, bool) or packaging_rev < 0:
        raise error_cls(f"invalid packaging_revision {packaging_rev!r} (must be non-negative integer)")
    return upstream_rev + packaging_rev


def upstream_revision_from_effective(
    effective_rev: int,
    packaging_rev: int,
    *,
    error_cls: type[Exception] = ValueError,
) -> int:
    """Recover upstream os01-packages revision from effective revision and offset."""
    if not isinstance(effective_rev, int) or isinstance(effective_rev, bool) or effective_rev <= 0:
        raise error_cls(f"invalid effective revision {effective_rev!r} (must be positive integer)")
    if not isinstance(packaging_rev, int) or isinstance(packaging_rev, bool) or packaging_rev < 0:
        raise error_cls(f"invalid packaging_revision {packaging_rev!r} (must be non-negative integer)")
    upstream = effective_rev - packaging_rev
    if upstream <= 0:
        raise error_cls(
            f"effective revision {effective_rev} - packaging_revision {packaging_rev} "
            f"= {upstream} is not a positive upstream revision"
        )
    return upstream


def load_external_package_output_map(
    external_path: Path,
    *,
    error_cls: type[Exception] = ValueError,
) -> dict[str, list[str]]:
    """Return mapping of upstream package name -> sorted list of external.json output names."""
    if not external_path.is_file():
        return {}
    try:
        doc = json.loads(external_path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        raise error_cls(f"cannot read {external_path}: {exc}") from exc
    out_map: dict[str, list[str]] = {}
    for out_name, entry in sorted((doc.get("packages") or {}).items()):
        if not isinstance(entry, dict):
            continue
        pkg_name = entry.get("package", out_name)
        if not isinstance(pkg_name, str) or not pkg_name:
            pkg_name = out_name
        out_map.setdefault(pkg_name, []).append(out_name)
    return out_map


def load_external_packaging_revisions(
    external_path: Path,
    *,
    error_cls: type[Exception] = ValueError,
) -> dict[str, int]:
    """Return {output_name: packaging_revision} for all entries in external.json.

    If a multi-output package has outputs with a non-zero offset, each output is
    stored under its own output_name (preventing clobbering across sibling outputs).
    """
    if not external_path.is_file():
        return {}
    try:
        doc = json.loads(external_path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        raise error_cls(f"cannot read {external_path}: {exc}") from exc
    revs: dict[str, int] = {}
    for out_name, entry in sorted((doc.get("packages") or {}).items()):
        if not isinstance(entry, dict):
            continue
        revs[out_name] = validate_packaging_revision(
            entry, out_name, forbid_revision=False, error_cls=error_cls
        )
    return revs
