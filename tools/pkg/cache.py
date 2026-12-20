#!/usr/bin/env python3
"""Content-addressed object cache for OS01 package artifacts.

Default root: ~/.cache/os01/objects/sha256/
Layout:
  <root>/<digest>                  verified object payload
  <root>/.meta/<digest>.json       context metadata (target/abi/variant/...)
  <root>/.locks/<digest>.lock      per-object advisory lock

Writers take the per-object lock, write a unique temporary file, fsync, and
atomically replace the final path.  Readers only ever observe a complete object
and always verify its sha256 before returning bytes.
"""

from __future__ import annotations

import contextlib
import fcntl
import hashlib
import json
import os
import tempfile
from pathlib import Path
from typing import Iterator

DEFAULT_CACHE_ROOT = Path.home() / ".cache" / "os01" / "objects" / "sha256"
CONTEXT_KEYS = ("target", "abi", "variant", "mode", "platform")


class CacheError(RuntimeError):
    pass


def _sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


class Cache:
    def __init__(self, root: str | os.PathLike[str] | None = None) -> None:
        if root is None:
            root = os.environ.get("OS01_CACHE_ROOT") or DEFAULT_CACHE_ROOT
        self.root = Path(root).expanduser()
        self.meta_dir = self.root / ".meta"
        self.lock_dir = self.root / ".locks"

    def object_path(self, digest: str) -> Path:
        return self.root / digest

    def meta_path(self, digest: str) -> Path:
        return self.meta_dir / f"{digest}.json"

    def _lock_path(self, digest: str) -> Path:
        return self.lock_dir / f"{digest}.lock"

    @contextlib.contextmanager
    def _locked(self, digest: str) -> Iterator[None]:
        self.lock_dir.mkdir(parents=True, exist_ok=True)
        with self._lock_path(digest).open("a+b") as handle:
            fcntl.flock(handle.fileno(), fcntl.LOCK_EX)
            try:
                yield
            finally:
                fcntl.flock(handle.fileno(), fcntl.LOCK_UN)

    @staticmethod
    def _normalize_context(context: dict | None) -> dict | None:
        if context is None:
            return None
        return {k: context[k] for k in CONTEXT_KEYS if k in context and context[k] not in (None, "")}

    def _read_meta(self, digest: str) -> dict | None:
        path = self.meta_path(digest)
        if not path.is_file():
            return None
        try:
            data = json.loads(path.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError) as exc:
            raise CacheError(f"cache metadata corrupt for {digest}: {exc}") from exc
        if not isinstance(data, dict):
            raise CacheError(f"cache metadata corrupt for {digest}: not an object")
        return data

    def _context_matches(self, digest: str, context: dict | None) -> bool:
        context = self._normalize_context(context)
        meta = self._read_meta(digest)
        if meta is None:
            # Objects without metadata are only usable when no context was
            # requested; this keeps test fixtures conservative.
            return context is None or context == {}
        if meta.get("sha256") not in (None, digest):
            raise CacheError(f"cache metadata digest mismatch for {digest}")
        if context is None:
            return True
        stored = {k: meta.get(k) for k in CONTEXT_KEYS if meta.get(k) not in (None, "")}
        return stored == context

    def get(self, digest: str, context: dict | None = None) -> bytes | None:
        """Return verified bytes, or None on a miss/context mismatch.

        A present object whose content no longer hashes to its name is
        corruption and raises CacheError (never silently reused).
        """
        if not isinstance(digest, str) or len(digest) != 64 or any(c not in "0123456789abcdef" for c in digest):
            raise CacheError(f"invalid object digest: {digest!r}")
        path = self.object_path(digest)
        if not path.is_file():
            return None
        if not self._context_matches(digest, context):
            return None
        data = path.read_bytes()
        actual = _sha256(data)
        if actual != digest:
            raise CacheError(f"cached object digest mismatch for {digest}: got {actual}")
        return data

    def lookup(self, digest: str, context: dict | None = None) -> bool:
        try:
            return self.get(digest, context=context) is not None
        except CacheError:
            raise

    def put(self, digest: str, data: bytes, context: dict | None = None) -> Path:
        if not isinstance(digest, str) or len(digest) != 64 or any(c not in "0123456789abcdef" for c in digest):
            raise CacheError(f"invalid object digest: {digest!r}")
        actual = _sha256(data)
        if actual != digest:
            raise CacheError(f"refusing to store object with digest {digest}: content hashes to {actual}")
        context = self._normalize_context(context)
        self.root.mkdir(parents=True, exist_ok=True)
        path = self.object_path(digest)
        # Fast path: an existing verified object with compatible context.
        if path.is_file() and self._context_matches(digest, context):
            if _sha256_file(path) == digest:
                return path
        with self._locked(digest):
            if path.is_file():
                if _sha256_file(path) != digest:
                    raise CacheError(f"existing cached object corrupt for {digest}")
                if not self._context_matches(digest, context):
                    stored = self._read_meta(digest)
                    raise CacheError(
                        f"cache context mismatch for {digest}: requested {context!r}, stored {stored!r}"
                    )
                return path
            fd, tmp_name = tempfile.mkstemp(prefix=f".{digest}.", suffix=".tmp", dir=self.root)
            tmp = Path(tmp_name)
            try:
                with os.fdopen(fd, "wb") as handle:
                    handle.write(data)
                    handle.flush()
                    os.fsync(handle.fileno())
                if _sha256_file(tmp) != digest:
                    raise CacheError(f"temporary object digest mismatch for {digest}")
                self.meta_dir.mkdir(parents=True, exist_ok=True)
                if context is not None:
                    meta_tmp = self.meta_dir / f".{digest}.meta.tmp.{os.getpid()}"
                    meta_payload = {"sha256": digest, **context}
                    meta_tmp.write_text(json.dumps(meta_payload, sort_keys=True) + "\n", encoding="utf-8")
                    os.replace(meta_tmp, self.meta_path(digest))
                os.replace(tmp, path)
            finally:
                with contextlib.suppress(FileNotFoundError):
                    tmp.unlink()
        return path
