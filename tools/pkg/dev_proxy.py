#!/usr/bin/env python3
"""Host-side Local Overlay Proxy for ospkg --dev-repo fast iteration.

Serves locally built `.ospkg` files from `--overlay-dir` on top of an upstream
GCS (or HTTP) ospkg v2 channel, transparently proxying and disk-caching
unmodified objects from upstream.
"""

from __future__ import annotations

import argparse
import hashlib
import http.server
import io
import json
import os
import re
import socket
import sys
import tarfile
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.pkg import signing, v2  # noqa: E402
from tools.pkg._common import resolve_store_url as _common_resolve_store_url  # noqa: E402

HEX64_RE = re.compile(r"^[0-9a-f]{64}$")
ELF_MACHINE_BY_ARCH: dict[str, int] = {"x86_64": 62, "aarch64": 183}

PROFILE_GEOMETRY: dict[str, dict[str, str]] = {
    "x86_64-clang": {
        "target": "x86_64-clang",
        "arch": "x86_64",
        "platform": "x86_64-uefi",
        "abi": "x86_64-sysv",
    },
    "aarch64-clang": {
        "target": "aarch64-clang",
        "arch": "aarch64",
        "platform": "qemu-virt",
        "abi": "aarch64-aapcs",
    },
}


class DevProxyError(RuntimeError):
    pass


def _resolve_store_url(policy_path: Path, upstream: str | None) -> str:
    url = _common_resolve_store_url(policy_path, upstream, error_cls=DevProxyError)
    assert url is not None
    return url


def _load_trust_keys(trust_path: Path) -> list[dict[str, Any]]:
    doc = json.loads(trust_path.read_text(encoding="utf-8"))
    keys = doc.get("keys")
    if not isinstance(keys, list) or not keys:
        raise DevProxyError(f"no trust keys in {trust_path}")
    return keys


def _http_get_bytes(url: str, timeout: int = 30) -> bytes | None:
    req = urllib.request.Request(url, method="GET")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            return resp.read()
    except urllib.error.HTTPError as exc:
        if exc.code == 404:
            return None
        raise DevProxyError(f"GET {url} failed (HTTP {exc.code})") from exc
    except urllib.error.URLError as exc:
        raise DevProxyError(f"GET {url} failed: {exc}") from exc


def _inspect_ospkg_file(
    path: Path,
    *,
    expected_arch: str,
    expected_abi: str,
    compressor: Path | None = None,
    build_dir: Path | None = None,
) -> dict[str, Any]:
    archive_bytes = path.read_bytes()
    sha = v2.sha256_bytes(archive_bytes)
    raw = v2.decompress_tar_bytes(archive_bytes, compressor=compressor, build_dir=build_dir)
    pkginfo_bytes: bytes | None = None
    manifest_bytes: bytes | None = None
    with tarfile.open(fileobj=io.BytesIO(raw), mode="r:") as tf:
        for member in tf.getmembers():
            if member.name == "PKGINFO" and member.isreg():
                ef = tf.extractfile(member)
                if ef is not None:
                    pkginfo_bytes = ef.read()
            elif member.name == "MANIFEST" and member.isreg():
                ef = tf.extractfile(member)
                if ef is not None:
                    manifest_bytes = ef.read()
            if pkginfo_bytes is not None and manifest_bytes is not None:
                break
    if pkginfo_bytes is None or manifest_bytes is None:
        raise DevProxyError(f"{path}: missing PKGINFO or MANIFEST")
    pkginfo = v2.parse_pkginfo_bytes(pkginfo_bytes)
    manifest_sha = v2.sha256_bytes(manifest_bytes)
    if pkginfo.get("manifest_sha256") != manifest_sha:
        raise DevProxyError(
            f"{path}: PKGINFO manifest_sha256 mismatch ({pkginfo.get('manifest_sha256')} != {manifest_sha})"
        )
    if pkginfo.get("arch") != expected_arch or pkginfo.get("abi") != expected_abi:
        raise DevProxyError(
            f"{path}: target mismatch (got arch={pkginfo.get('arch')} abi={pkginfo.get('abi')}, "
            f"expected arch={expected_arch} abi={expected_abi})"
        )
    return {
        "name": pkginfo["name"],
        "version": pkginfo["version"],
        "revision": int(pkginfo["revision"]),
        "domain": pkginfo["domain"],
        "arch": pkginfo["arch"],
        "platform": pkginfo["platform"],
        "abi": pkginfo["abi"],
        "type": pkginfo["type"],
        "size": len(archive_bytes),
        "sha256": sha,
        "filename": f"objects/sha256/{sha}",
        "deps": pkginfo["deps"],
        "conflicts": pkginfo["conflicts"],
        "manifest_sha256": manifest_sha,
    }


def detect_lan_ip() -> str:
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
            s.connect(("8.8.8.8", 80))
            ip = s.getsockname()[0]
            if ip and not ip.startswith("127."):
                return ip
    except OSError:
        pass
    return "127.0.0.1"


class OverlayProxyState:
    def __init__(
        self,
        *,
        profile: str,
        overlay_dir: Path,
        upstream_url: str,
        channel: str = "testing",
        trust_keys: list[dict[str, Any]] | None = None,
        verify_upstream: bool = True,
        cache_dir: Path,
        upstream_ttl: int = 300,
        compressor: Path | None = None,
        build_dir: Path | None = None,
        bootstrap_binary: Path | None = None,
        quiet: bool = False,
    ) -> None:
        if profile not in PROFILE_GEOMETRY:
            raise DevProxyError(f"unsupported profile {profile!r}")
        geo = PROFILE_GEOMETRY[profile]
        self.profile = profile
        self.target = geo["target"]
        self.arch = geo["arch"]
        self.platform = geo["platform"]
        self.abi = geo["abi"]
        self.overlay_dir = overlay_dir
        self.upstream_url = upstream_url.rstrip("/")
        self.channel = channel
        self.trust_keys = trust_keys or []
        self.verify_upstream = verify_upstream
        self.cache_dir = cache_dir
        self.upstream_ttl = max(1, upstream_ttl)
        self.compressor = compressor
        self.build_dir = build_dir
        self.bootstrap_binary = bootstrap_binary
        self.quiet = quiet

        self._lock = threading.Lock()
        self._upstream_fetched_at = 0.0
        self._upstream_snapshot: str | None = None
        self._upstream_records: dict[str, dict[str, Any]] = {}
        # Cache keyed by (str(path), mtime_ns, size) -> record dict
        self._overlay_cache: dict[tuple[str, int, int], dict[str, Any]] = {}
        self._local_objects: dict[str, Path] = {}

    def _log(self, msg: str) -> None:
        if not self.quiet:
            print(msg, flush=True)

    def _refresh_upstream_locked(self, now: float) -> None:
        if self._upstream_fetched_at > 0 and (now - self._upstream_fetched_at) < self.upstream_ttl:
            return
        cur_url = (
            f"{self.upstream_url}/channels/{self.channel}/"
            f"{self.arch}/{self.platform}/{self.abi}/current"
        )
        cur_bytes = _http_get_bytes(cur_url)
        if cur_bytes is None:
            self._upstream_snapshot = None
            self._upstream_records = {}
            self._upstream_fetched_at = now
            return

        if self.verify_upstream:
            verified = signing.verify_channel_current(
                cur_bytes, self.trust_keys, expected_channel=self.channel
            )
            payload = verified["payload"]
        else:
            payload = signing.parse_channel_current(cur_bytes)["payload"]

        snapshot = payload["snapshot"]
        if (
            payload["arch"] != self.arch
            or payload["platform"] != self.platform
            or payload["abi"] != self.abi
        ):
            raise DevProxyError(
                f"upstream channel pointer target mismatch: {payload}"
            )

        snap_base = f"{self.upstream_url}/snapshots/{snapshot}/{self.arch}/{self.platform}/{self.abi}"
        expected_idx_sha: str | None = None
        if self.verify_upstream:
            rel_bytes = _http_get_bytes(f"{snap_base}/release.json")
            sig_bytes = _http_get_bytes(f"{snap_base}/release.sig")
            if rel_bytes is None or sig_bytes is None:
                raise DevProxyError(f"upstream missing release.json or release.sig for {snapshot}")
            actual_rel_sha = v2.sha256_bytes(rel_bytes)
            if actual_rel_sha != payload["release_sha256"]:
                raise DevProxyError(
                    f"upstream release.json sha256 mismatch ({actual_rel_sha} != {payload['release_sha256']})"
                )
            signing.verify_release_signature(sig_bytes, rel_bytes, self.trust_keys)
            rel_doc = json.loads(rel_bytes.decode("utf-8"))
            expected_idx_sha = rel_doc.get("index_sha256")
            if not isinstance(expected_idx_sha, str) or not HEX64_RE.fullmatch(expected_idx_sha):
                raise DevProxyError(f"upstream release.json missing valid index_sha256")

        idx_bytes = _http_get_bytes(f"{snap_base}/INDEX.v2")
        if idx_bytes is None:
            raise DevProxyError(f"upstream missing INDEX.v2 for {snapshot}")
        if expected_idx_sha is not None:
            actual_idx_sha = v2.sha256_bytes(idx_bytes)
            if actual_idx_sha != expected_idx_sha:
                raise DevProxyError(
                    f"upstream INDEX.v2 sha256 mismatch ({actual_idx_sha} != {expected_idx_sha})"
                )
        _, records = v2.parse_index_v2(idx_bytes)
        self._upstream_snapshot = snapshot
        self._upstream_records = {rec["name"]: rec for rec in records}
        self._upstream_fetched_at = now

    def _scan_overlays_locked(self) -> dict[str, dict[str, Any]]:
        overlays: dict[str, dict[str, Any]] = {}
        local_objs: dict[str, Path] = {}
        live_keys: set[tuple[str, int, int]] = set()
        if self.overlay_dir.is_dir():
            for entry in sorted(self.overlay_dir.iterdir()):
                name = entry.name
                if name.startswith(".") or not name.endswith(".ospkg") or not entry.is_file():
                    continue
                try:
                    st = entry.stat()
                except OSError:
                    continue
                cache_key = (str(entry), st.st_mtime_ns, st.st_size)
                live_keys.add(cache_key)
                rec = self._overlay_cache.get(cache_key)
                if rec is None:
                    try:
                        rec = _inspect_ospkg_file(
                            entry,
                            expected_arch=self.arch,
                            expected_abi=self.abi,
                            compressor=self.compressor,
                            build_dir=self.build_dir,
                        )
                    except (DevProxyError, v2.FormatError, tarfile.TarError, OSError) as exc:
                        self._log(f"[OVERLAY SKIP] {entry.name}: {exc}")
                        continue
                    self._overlay_cache[cache_key] = rec
                overlays[rec["name"]] = rec
                local_objs[rec["sha256"]] = entry
        for stale in list(self._overlay_cache):
            if stale not in live_keys:
                del self._overlay_cache[stale]
        self._local_objects = local_objs
        return overlays

    def build_index_bytes(self) -> bytes:
        with self._lock:
            self._refresh_upstream_locked(time.monotonic())
            overlays = self._scan_overlays_locked()
            merged = dict(self._upstream_records)
            merged.update(overlays)
            records = list(merged.values())
            hasher = hashlib.sha256()
            hasher.update((self._upstream_snapshot or "empty").encode("utf-8"))
            for name in sorted(overlays):
                hasher.update(f"\n{name}:{overlays[name]['sha256']}".encode("utf-8"))
            snap_id = f"local-dev-{hasher.hexdigest()[:8]}"
            meta = {
                "format": "2",
                "snapshot": snap_id,
                "channel": "local",
                "target": self.target,
                "arch": self.arch,
                "platform": self.platform,
                "abi": self.abi,
            }
            return v2.write_index_v2(records, meta)

    def resolve_object(self, digest: str) -> tuple[str, Path] | None:
        """Return (source_tag, file_path) for an object digest, or None if 404."""
        with self._lock:
            local_path = self._local_objects.get(digest)
            if local_path is None or not local_path.is_file():
                self._scan_overlays_locked()
                local_path = self._local_objects.get(digest)
            if local_path is not None and local_path.is_file():
                return ("LOCAL HIT", local_path)

        cache_path = self.cache_dir / "objects" / "sha256" / digest
        if cache_path.is_file():
            return ("CACHE HIT", cache_path)

        # Origin pull from upstream with SHA-256 verification and atomic cache write
        obj_url = f"{self.upstream_url}/objects/sha256/{digest}"
        req = urllib.request.Request(obj_url, method="GET")
        try:
            with urllib.request.urlopen(req, timeout=60) as resp:
                cache_path.parent.mkdir(parents=True, exist_ok=True)
                tmp_path = cache_path.parent / f".{digest}.{os.getpid()}.{threading.get_ident()}.tmp"
                h = hashlib.sha256()
                try:
                    with tmp_path.open("wb") as fp:
                        while True:
                            chunk = resp.read(65536)
                            if not chunk:
                                break
                            h.update(chunk)
                            fp.write(chunk)
                    actual = h.hexdigest()
                    if actual != digest:
                        tmp_path.unlink(missing_ok=True)
                        raise DevProxyError(
                            f"upstream object digest mismatch for {digest}: got {actual}"
                        )
                    os.replace(tmp_path, cache_path)
                except Exception:
                    tmp_path.unlink(missing_ok=True)
                    raise
        except urllib.error.HTTPError as exc:
            if exc.code == 404:
                return None
            raise DevProxyError(f"GET {obj_url} failed (HTTP {exc.code})") from exc
        except urllib.error.URLError as exc:
            raise DevProxyError(f"GET {obj_url} failed: {exc}") from exc

        return ("GCS PROXY", cache_path)

    def resolve_bootstrap_binary(self) -> tuple[Path, str] | None:
        """Resolve and validate the host-built ospkg ELF binary for self-bootstrap."""
        candidate = self.bootstrap_binary
        if candidate is None and self.build_dir is not None:
            candidate = self.build_dir / "user" / "ospkg" / "ospkg.elf"
        if candidate is None or not candidate.is_file():
            return None
        try:
            with candidate.open("rb") as fp:
                hdr = fp.read(20)
                if len(hdr) < 20 or hdr[:4] != b"\x7fELF" or hdr[4] != 2 or hdr[5] != 1:
                    raise DevProxyError(
                        f"bootstrap binary {candidate} is not a 64-bit little-endian ELF"
                    )
                e_machine = int.from_bytes(hdr[18:20], "little")
                expected_machine = ELF_MACHINE_BY_ARCH.get(self.arch)
                if expected_machine is not None and e_machine != expected_machine:
                    raise DevProxyError(
                        f"bootstrap binary {candidate} e_machine={e_machine} "
                        f"does not match {self.arch} (expected {expected_machine})"
                    )
                h = hashlib.sha256()
                h.update(hdr)
                while True:
                    chunk = fp.read(65536)
                    if not chunk:
                        break
                    h.update(chunk)
        except OSError as exc:
            raise DevProxyError(f"failed to read bootstrap binary {candidate}: {exc}") from exc
        return (candidate, h.hexdigest())

    def healthz_payload(self) -> dict[str, Any]:
        with self._lock:
            overlays = self._scan_overlays_locked()
            return {
                "status": "ok",
                "profile": self.profile,
                "arch": self.arch,
                "platform": self.platform,
                "abi": self.abi,
                "channel": self.channel,
                "upstream": self.upstream_url,
                "upstream_snapshot": self._upstream_snapshot,
                "overlays": sorted(
                    [
                        {
                            "name": rec["name"],
                            "version": rec["version"],
                            "revision": rec["revision"],
                            "sha256": rec["sha256"],
                            "size": rec["size"],
                        }
                        for rec in overlays.values()
                    ],
                    key=lambda x: x["name"],
                ),
            }


def make_http_server(
    state: OverlayProxyState, host: str, port: int
) -> http.server.ThreadingHTTPServer:
    expected_index_path = f"/dev/{state.arch}/{state.platform}/{state.abi}/INDEX.v2"

    class DevProxyHandler(http.server.BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, fmt: str, *args: object) -> None:
            return

        def _send_bytes(self, status: int, content_type: str, body: bytes) -> None:
            self.send_response(status)
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(body)

        def _send_file(self, path: Path, content_type: str) -> None:
            size = path.stat().st_size
            self.send_response(200)
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(size))
            self.send_header("Connection", "close")
            self.end_headers()
            with path.open("rb") as fp:
                while True:
                    chunk = fp.read(65536)
                    if not chunk:
                        break
                    self.wfile.write(chunk)

        def do_GET(self) -> None:  # noqa: N802
            path = urllib.parse.urlparse(self.path).path
            try:
                if path == "/healthz":
                    payload = json.dumps(state.healthz_payload(), indent=2, sort_keys=True).encode("utf-8")
                    self._send_bytes(200, "application/json", payload)
                    return

                if path == expected_index_path:
                    idx = state.build_index_bytes()
                    state._log(f"[INDEX] {path} ({len(idx)} bytes)")
                    self._send_bytes(200, "text/plain; charset=utf-8", idx)
                    return

                if path.startswith("/objects/sha256/"):
                    digest = path[len("/objects/sha256/"):]
                    if not HEX64_RE.fullmatch(digest):
                        self._send_bytes(400, "text/plain; charset=utf-8", b"invalid sha256 digest\n")
                        return
                    resolved = state.resolve_object(digest)
                    if resolved is None:
                        self._send_bytes(404, "text/plain; charset=utf-8", b"object not found\n")
                        return
                    tag, file_path = resolved
                    state._log(f"[{tag}] objects/sha256/{digest[:12]}... ({file_path.name})")
                    self._send_file(file_path, "application/octet-stream")
                    return

                if path == "/bootstrap/ospkg":
                    resolved_bin = state.resolve_bootstrap_binary()
                    if resolved_bin is None:
                        self._send_bytes(404, "text/plain; charset=utf-8", b"bootstrap binary not found\n")
                        return
                    bin_path, _digest = resolved_bin
                    state._log(f"[BOOTSTRAP] /bootstrap/ospkg ({bin_path})")
                    self._send_file(bin_path, "application/octet-stream")
                    return

                if path == "/bootstrap/ospkg.sha256":
                    resolved_bin = state.resolve_bootstrap_binary()
                    if resolved_bin is None:
                        self._send_bytes(404, "text/plain; charset=utf-8", b"bootstrap binary not found\n")
                        return
                    _bin_path, digest = resolved_bin
                    body = f"{digest}  ospkg\n".encode("utf-8")
                    self._send_bytes(200, "text/plain; charset=utf-8", body)
                    return

                self._send_bytes(404, "text/plain; charset=utf-8", b"not found\n")
            except (DevProxyError, signing.SigningError, v2.FormatError) as exc:
                state._log(f"[ERROR] {path}: {exc}")
                self._send_bytes(502, "text/plain; charset=utf-8", f"proxy error: {exc}\n".encode("utf-8"))

    class ReusableThreadingHTTPServer(http.server.ThreadingHTTPServer):
        allow_reuse_address = True

    return ReusableThreadingHTTPServer((host, port), DevProxyHandler)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Host-side Local Overlay Proxy for ospkg --dev-repo")
    parser.add_argument("--profile", default="aarch64-clang", choices=sorted(PROFILE_GEOMETRY))
    parser.add_argument("--overlay-dir", type=Path, default=None)
    parser.add_argument("--policy", type=Path, default=ROOT / "config" / "ospkg" / "release-policy.json")
    parser.add_argument("--upstream", default=None)
    parser.add_argument("--trust", type=Path, default=ROOT / "config" / "ospkg" / "trust.json")
    parser.add_argument("--no-verify-upstream", action="store_true")
    parser.add_argument("--channel", default="testing", choices=["testing", "stable"])
    parser.add_argument("--host", default="0.0.0.0")
    parser.add_argument("--port", type=int, default=8080)
    parser.add_argument("--cache-dir", type=Path, default=None)
    parser.add_argument("--upstream-ttl", type=int, default=300)
    parser.add_argument("--compressor", type=Path, default=None)
    parser.add_argument("--bootstrap-binary", type=Path, default=None)
    args = parser.parse_args(argv)

    build_dir = ROOT / "build" / args.profile
    overlay_dir = args.overlay_dir or (build_dir / "dev-pkgs")
    cache_dir = args.cache_dir or (build_dir / "dev-proxy-cache")
    overlay_dir.mkdir(parents=True, exist_ok=True)
    cache_dir.mkdir(parents=True, exist_ok=True)

    try:
        upstream_url = _resolve_store_url(args.policy, args.upstream)
        trust_keys = [] if args.no_verify_upstream else _load_trust_keys(args.trust)
        state = OverlayProxyState(
            profile=args.profile,
            overlay_dir=overlay_dir,
            upstream_url=upstream_url,
            channel=args.channel,
            trust_keys=trust_keys,
            verify_upstream=not args.no_verify_upstream,
            cache_dir=cache_dir,
            upstream_ttl=args.upstream_ttl,
            compressor=args.compressor,
            build_dir=build_dir,
            bootstrap_binary=args.bootstrap_binary,
        )
        server = make_http_server(state, args.host, args.port)
    except (DevProxyError, OSError, ValueError) as exc:
        print(f"dev_proxy: error: {exc}", file=sys.stderr)
        return 1

    display_ip = detect_lan_ip() if args.host in ("0.0.0.0", "") else args.host
    bound_port = server.server_address[1]
    print(f"ospkg dev-proxy listening on http://{args.host}:{bound_port}")
    print(f"  profile     : {args.profile} ({state.arch}/{state.platform}/{state.abi})")
    print(f"  overlay dir : {overlay_dir}")
    print(f"  upstream    : {upstream_url} (channel={args.channel}, verify={not args.no_verify_upstream})")
    print(f"  cache dir   : {cache_dir}")
    print(f"  board cmd   : ospkg --dev-repo http://{display_ip}:{bound_port} upgrade")
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\ndev_proxy: shutting down")
    finally:
        server.server_close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
