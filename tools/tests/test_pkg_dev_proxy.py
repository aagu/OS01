#!/usr/bin/env python3
"""Unit tests for tools/pkg/dev_proxy.py and single-package dev build helpers."""

from __future__ import annotations

import http.server
import json
import sys
import tempfile
import threading
import time
import unittest
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.pkg import dev_proxy, native, signing, v2  # noqa: E402


class _MockUpstreamStore:
    def __init__(self) -> None:
        self.objects: dict[str, bytes] = {}
        self.hits: list[str] = []
        store = self

        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, fmt: str, *args: object) -> None:
                return

            def do_GET(self) -> None:  # noqa: N802
                rel = urllib.parse.urlparse(self.path).path.lstrip("/")
                store.hits.append(rel)
                if rel in store.objects:
                    data = store.objects[rel]
                    self.send_response(200)
                    self.send_header("Content-Length", str(len(data)))
                    self.end_headers()
                    self.wfile.write(data)
                    return
                self.send_response(404)
                self.end_headers()

        self._server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.url = f"http://127.0.0.1:{self._server.server_port}"
        self._thread = threading.Thread(target=self._server.serve_forever, daemon=True)

    def __enter__(self) -> _MockUpstreamStore:
        self._thread.start()
        return self

    def __exit__(self, *exc: object) -> None:
        self._server.shutdown()
        self._server.server_close()


def _build_dummy_pkg(
    name: str,
    payload: bytes,
    *,
    version: str = "0.1.0",
    revision: int = 1,
    arch: str = "aarch64",
    abi: str = "aarch64-aapcs",
) -> tuple[bytes, dict]:
    pkg = {
        "name": name,
        "version": version,
        "revision": revision,
        "domain": "runtime",
        "arch": arch,
        "platform": "any",
        "abi": abi,
        "type": "user",
        "reboot_required": False,
        "deps": [],
        "conflicts": [],
        "description": f"test {name}",
        "license": "MIT",
        "protected": False,
        "test_only": False,
        "license_files": [],
        "config_files": [],
        "instance_dirs": [],
        "services": [],
        "startup": [],
        "applets": [],
    }
    files = [{"path": f"/bin/{name}", "data": payload, "mode": 0o755}]
    return v2.build_package_archive(pkg, files, [], compression="gzip")


def _http_get(url: str) -> tuple[int, bytes]:
    try:
        with urllib.request.urlopen(url, timeout=15) as resp:
            return resp.status, resp.read()
    except urllib.error.HTTPError as exc:
        return exc.code, exc.read()


class DevProxyTests(unittest.TestCase):
    def test_overlay_index_local_hit_gcs_proxy_cache_hot_reload_and_healthz(self) -> None:
        priv = signing.generate_private_key("testing-test-1", "testing")
        trust_keys = [
            {
                "key_id": priv["key_id"],
                "channel": "testing",
                "alg": signing.ALG,
                "public_key": priv["public_key"],
            }
        ]

        up_pkg_a, up_rec_a = _build_dummy_pkg("fand", b"upstream-fand-v1")
        up_pkg_b, up_rec_b = _build_dummy_pkg("console", b"upstream-console-v1")
        loc_pkg_a1, loc_rec_a1 = _build_dummy_pkg("fand", b"local-fand-v1-override")
        loc_pkg_a2, loc_rec_a2 = _build_dummy_pkg("fand", b"local-fand-v2-hot-reloaded")

        snap = "2026-12-31-0001"
        meta = {
            "format": "2",
            "snapshot": snap,
            "channel": "testing",
            "target": "aarch64-clang",
            "arch": "aarch64",
            "platform": "qemu-virt",
            "abi": "aarch64-aapcs",
        }
        up_index = v2.write_index_v2([up_rec_a, up_rec_b], meta)
        rel_doc = {
            "format": 2,
            "channel": "testing",
            "snapshot": snap,
            "target": "aarch64-clang",
            "arch": "aarch64",
            "platform": "qemu-virt",
            "abi": "aarch64-aapcs",
            "index": "INDEX.v2",
            "index_sha256": v2.sha256_bytes(up_index),
        }
        rel_bytes = (json.dumps(rel_doc, indent=2, sort_keys=True) + "\n").encode("utf-8")
        rel_sig = signing.make_release_signature(rel_bytes, priv)
        cur_bytes = signing.make_channel_current(
            {
                "format": 2,
                "channel": "testing",
                "arch": "aarch64",
                "platform": "qemu-virt",
                "abi": "aarch64-aapcs",
                "sequence": 1,
                "snapshot": snap,
                "release_sha256": v2.sha256_bytes(rel_bytes),
            },
            priv,
        )

        with tempfile.TemporaryDirectory() as td, _MockUpstreamStore() as upstream:
            tmp = Path(td)
            snap_prefix = f"snapshots/{snap}/aarch64/qemu-virt/aarch64-aapcs"
            upstream.objects["channels/testing/aarch64/qemu-virt/aarch64-aapcs/current"] = cur_bytes
            upstream.objects[f"{snap_prefix}/release.json"] = rel_bytes
            upstream.objects[f"{snap_prefix}/release.sig"] = rel_sig
            upstream.objects[f"{snap_prefix}/INDEX.v2"] = up_index
            upstream.objects[f"objects/sha256/{up_rec_a['sha256']}"] = up_pkg_a
            upstream.objects[f"objects/sha256/{up_rec_b['sha256']}"] = up_pkg_b

            overlay_dir = tmp / "dev-pkgs"
            overlay_dir.mkdir()
            cache_dir = tmp / "cache"
            cache_dir.mkdir()
            (overlay_dir / "fand.ospkg").write_bytes(loc_pkg_a1)
            # Hidden temp files must be ignored
            (overlay_dir / ".fand.ospkg.999.tmp").write_bytes(b"corrupt")

            state = dev_proxy.OverlayProxyState(
                profile="aarch64-clang",
                overlay_dir=overlay_dir,
                upstream_url=upstream.url,
                channel="testing",
                trust_keys=trust_keys,
                verify_upstream=True,
                cache_dir=cache_dir,
                upstream_ttl=300,
                quiet=True,
            )
            srv = dev_proxy.make_http_server(state, "127.0.0.1", 0)
            t = threading.Thread(target=srv.serve_forever, daemon=True)
            t.start()
            proxy_url = f"http://127.0.0.1:{srv.server_port}"
            try:
                # 1. Fetch synthesized INDEX.v2
                status, body = _http_get(f"{proxy_url}/dev/aarch64/qemu-virt/aarch64-aapcs/INDEX.v2")
                self.assertEqual(status, 200)
                idx_meta, recs = v2.parse_index_v2(body)
                self.assertEqual(idx_meta["channel"], "local")
                self.assertTrue(idx_meta["snapshot"].startswith("local-dev-"))
                by_name = {r["name"]: r for r in recs}
                self.assertEqual(by_name["fand"]["sha256"], loc_rec_a1["sha256"])
                self.assertEqual(by_name["console"]["sha256"], up_rec_b["sha256"])

                # 2. Local overlay object hit (must not hit upstream objects/)
                status, obj_body = _http_get(f"{proxy_url}/objects/sha256/{loc_rec_a1['sha256']}")
                self.assertEqual(status, 200)
                self.assertEqual(obj_body, loc_pkg_a1)

                # 3. Upstream miss -> origin pull + disk cache hit on second GET
                hits_before = len(upstream.hits)
                status, obj_b1 = _http_get(f"{proxy_url}/objects/sha256/{up_rec_b['sha256']}")
                self.assertEqual(status, 200)
                self.assertEqual(obj_b1, up_pkg_b)
                self.assertEqual(len(upstream.hits), hits_before + 1)

                status, obj_b2 = _http_get(f"{proxy_url}/objects/sha256/{up_rec_b['sha256']}")
                self.assertEqual(status, 200)
                self.assertEqual(obj_b2, up_pkg_b)
                self.assertEqual(len(upstream.hits), hits_before + 1)  # served from disk cache

                # 4. Hot-reload overlay without restarting proxy
                time.sleep(0.02)
                (overlay_dir / "fand.ospkg").write_bytes(loc_pkg_a2)
                status, body2 = _http_get(f"{proxy_url}/dev/aarch64/qemu-virt/aarch64-aapcs/INDEX.v2")
                self.assertEqual(status, 200)
                _, recs2 = v2.parse_index_v2(body2)
                by_name2 = {r["name"]: r for r in recs2}
                self.assertEqual(by_name2["fand"]["sha256"], loc_rec_a2["sha256"])

                # 5. Invalid digest returns 400
                status, _ = _http_get(f"{proxy_url}/objects/sha256/not-a-valid-sha")
                self.assertEqual(status, 400)

                # 6. /healthz reports upstream snapshot and loaded overlay
                status, hbody = _http_get(f"{proxy_url}/healthz")
                self.assertEqual(status, 200)
                hdoc = json.loads(hbody.decode("utf-8"))
                self.assertEqual(hdoc["status"], "ok")
                self.assertEqual(hdoc["upstream_snapshot"], snap)
                self.assertEqual([o["name"] for o in hdoc["overlays"]], ["fand"])
            finally:
                srv.shutdown()
                srv.server_close()

    def test_native_prereqs_single_package(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            rc = native.main(
                [
                    "prereqs",
                    "--package",
                    "fand",
                    "--arch",
                    "aarch64",
                    "--artifact-dir",
                    f"{td}/art",
                    "--sysroot",
                    f"{td}/sysroot",
                    "--source-root",
                    str(ROOT),
                    "--build-dir",
                    td,
                ]
            )
            self.assertEqual(rc, 0)


    def test_bootstrap_ospkg_endpoints(self) -> None:
        def _fake_elf64_le(e_machine: int, payload: bytes = b"OSPKG-TEST") -> bytes:
            hdr = bytearray(64)
            hdr[0:4] = b"\x7fELF"
            hdr[4] = 2  # ELFCLASS64
            hdr[5] = 1  # ELFDATA2LSB
            hdr[18:20] = e_machine.to_bytes(2, "little")
            return bytes(hdr) + payload

        with _MockUpstreamStore() as upstream, tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            overlay_dir = td_path / "overlay"
            cache_dir = td_path / "cache"
            overlay_dir.mkdir()
            cache_dir.mkdir()

            # 1. Missing bootstrap binary -> 404
            state_missing = dev_proxy.OverlayProxyState(
                profile="aarch64-clang",
                overlay_dir=overlay_dir,
                upstream_url=upstream.url,
                verify_upstream=False,
                cache_dir=cache_dir,
                bootstrap_binary=td_path / "missing.elf",
                quiet=True,
            )
            srv = dev_proxy.make_http_server(state_missing, "127.0.0.1", 0)
            url = f"http://127.0.0.1:{srv.server_address[1]}"
            t = threading.Thread(target=srv.serve_forever, daemon=True)
            t.start()
            try:
                self.assertEqual(_http_get(f"{url}/bootstrap/ospkg")[0], 404)
                self.assertEqual(_http_get(f"{url}/bootstrap/ospkg.sha256")[0], 404)
            finally:
                srv.shutdown()
                srv.server_close()

            # 2. Valid aarch64 ELF -> 200 with matching sha256
            good_elf = td_path / "ospkg-aarch64.elf"
            good_bytes = _fake_elf64_le(183, b"aarch64-ospkg-payload")
            good_elf.write_bytes(good_bytes)
            state_good = dev_proxy.OverlayProxyState(
                profile="aarch64-clang",
                overlay_dir=overlay_dir,
                upstream_url=upstream.url,
                verify_upstream=False,
                cache_dir=cache_dir,
                bootstrap_binary=good_elf,
                quiet=True,
            )
            srv = dev_proxy.make_http_server(state_good, "127.0.0.1", 0)
            url = f"http://127.0.0.1:{srv.server_address[1]}"
            t = threading.Thread(target=srv.serve_forever, daemon=True)
            t.start()
            try:
                st_bin, body_bin = _http_get(f"{url}/bootstrap/ospkg")
                self.assertEqual(st_bin, 200)
                self.assertEqual(body_bin, good_bytes)
                st_sha, body_sha = _http_get(f"{url}/bootstrap/ospkg.sha256")
                self.assertEqual(st_sha, 200)
                expected_sha = v2.sha256_bytes(good_bytes)
                self.assertEqual(body_sha.decode("utf-8"), f"{expected_sha}  ospkg\n")
            finally:
                srv.shutdown()
                srv.server_close()

            # 3. Wrong e_machine (x86_64=62 on aarch64 proxy) -> 502
            bad_elf = td_path / "ospkg-x86_64.elf"
            bad_elf.write_bytes(_fake_elf64_le(62, b"wrong-arch"))
            state_bad = dev_proxy.OverlayProxyState(
                profile="aarch64-clang",
                overlay_dir=overlay_dir,
                upstream_url=upstream.url,
                verify_upstream=False,
                cache_dir=cache_dir,
                bootstrap_binary=bad_elf,
                quiet=True,
            )
            srv = dev_proxy.make_http_server(state_bad, "127.0.0.1", 0)
            url = f"http://127.0.0.1:{srv.server_address[1]}"
            t = threading.Thread(target=srv.serve_forever, daemon=True)
            t.start()
            try:
                self.assertEqual(_http_get(f"{url}/bootstrap/ospkg")[0], 502)
                self.assertEqual(_http_get(f"{url}/bootstrap/ospkg.sha256")[0], 502)
            finally:
                srv.shutdown()
                srv.server_close()


if __name__ == "__main__":
    unittest.main()
