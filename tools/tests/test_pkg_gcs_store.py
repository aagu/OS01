#!/usr/bin/env python3
"""GCS sync and anonymous public verification tests against a local fake GCS."""

from __future__ import annotations

import json
import sys
import tempfile
import threading
import unittest
import urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))
TESTS_DIR = Path(__file__).resolve().parent
if str(TESTS_DIR) not in sys.path:
    sys.path.insert(0, str(TESTS_DIR))

from tools.pkg import gcs_store, release, signing  # noqa: E402
from test_pkg_release import (  # noqa: E402
    PROFILE,
    make_lock,
    make_local_repo,
    make_package,
    sha_bytes,
    test_key,
    trust_entry,
)


class FakeGcsState:
    def __init__(self, bucket: str = "craton-repo") -> None:
        self.bucket = bucket
        self.lock = threading.RLock()
        self.objects: dict[str, dict[str, object]] = {}
        self.generation = 0
        self.requests: list[tuple[str, str, str | None]] = []
        self.before_upload = None

    def put(self, name: str, data: bytes) -> str:
        with self.lock:
            self.generation += 1
            gen = str(self.generation)
            self.objects[name] = {"data": data, "generation": gen}
            return gen

    def bump_generation(self, name: str) -> None:
        with self.lock:
            self.generation += 1
            entry = self.objects[name]
            entry["generation"] = str(self.generation)

    def upload(self, name: str, data: bytes, precondition: str | None) -> tuple[int, dict]:
        with self.lock:
            callback = self.before_upload
            if callback is not None:
                callback(name)
            existing = self.objects.get(name)
            if precondition == "0":
                if existing is not None:
                    return 412, {"error": "precondition failed"}
            else:
                if existing is None or str(existing["generation"]) != precondition:
                    return 412, {"error": "precondition failed"}
            self.generation += 1
            gen = str(self.generation)
            self.objects[name] = {"data": data, "generation": gen}
            return 200, {"name": name, "generation": gen, "size": str(len(data))}


class _Handler(BaseHTTPRequestHandler):
    state: FakeGcsState

    def log_message(self, format, *args):  # noqa: A002
        pass

    def _send(self, status: int, body: bytes, content_type: str = "application/json") -> None:
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        if body:
            self.wfile.write(body)

    def do_GET(self) -> None:  # noqa: N802
        state = self.state
        auth = self.headers.get("Authorization")
        state.requests.append(("GET", self.path, auth))
        parsed = urllib.parse.urlsplit(self.path)
        bucket_prefix = f"/storage/v1/b/{state.bucket}/o/"
        if parsed.path.startswith(bucket_prefix):
            name = urllib.parse.unquote(parsed.path[len(bucket_prefix):])
            query = urllib.parse.parse_qs(parsed.query)
            with state.lock:
                entry = state.objects.get(name)
            if entry is None:
                self._send(404, b'{"error":"not found"}')
                return
            if query.get("alt") == ["media"]:
                self._send(200, entry["data"], "application/octet-stream")
                return
            doc = {
                "name": name,
                "generation": entry["generation"],
                "size": str(len(entry["data"])),
            }
            self._send(200, json.dumps(doc).encode("utf-8"))
            return
        public_prefix = f"/{state.bucket}/"
        if parsed.path.startswith(public_prefix):
            name = urllib.parse.unquote(parsed.path[len(public_prefix):])
            with state.lock:
                entry = state.objects.get(name)
            if entry is None:
                self._send(404, b"not found", "text/plain")
                return
            self._send(200, entry["data"], "application/octet-stream")
            return
        self._send(404, b"not found", "text/plain")

    def do_PATCH(self) -> None:  # noqa: N802
        state = self.state
        auth = self.headers.get("Authorization")
        state.requests.append(("PATCH", self.path, auth))
        parsed = urllib.parse.urlsplit(self.path)
        bucket_prefix = f"/storage/v1/b/{state.bucket}/o/"
        if not parsed.path.startswith(bucket_prefix):
            self._send(404, b'{"error":"not found"}')
            return
        name = urllib.parse.unquote(parsed.path[len(bucket_prefix):])
        length = int(self.headers.get("Content-Length", "0"))
        body = self.rfile.read(length) if length else b"{}"
        meta = json.loads(body.decode("utf-8"))
        with state.lock:
            entry = state.objects.get(name)
            if entry is None:
                self._send(404, b'{"error":"not found"}')
                return
            if "cacheControl" in meta:
                entry["cacheControl"] = meta["cacheControl"]
            doc = {
                "name": name,
                "generation": entry["generation"],
                "size": str(len(entry["data"])),
                "cacheControl": entry.get("cacheControl"),
            }
        self._send(200, json.dumps(doc).encode("utf-8"))

    def do_POST(self) -> None:  # noqa: N802
        state = self.state
        auth = self.headers.get("Authorization")
        state.requests.append(("POST", self.path, auth))
        parsed = urllib.parse.urlsplit(self.path)
        upload_prefix = f"/upload/storage/v1/b/{state.bucket}/o"
        if not parsed.path.startswith(upload_prefix):
            self._send(404, b'{"error":"not found"}')
            return
        length = int(self.headers.get("Content-Length", "0"))
        data = self.rfile.read(length)
        query = urllib.parse.parse_qs(parsed.query)
        name = query.get("name", [""])[0]
        precondition = query.get("ifGenerationMatch", [None])[0]
        status, payload = state.upload(name, data, precondition)
        self._send(status, json.dumps(payload).encode("utf-8"))


class GcsStoreTests(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory()
        self.base = Path(self.tmp.name)
        self.state = FakeGcsState("craton-repo")
        handler = type("BoundHandler", (_Handler,), {"state": self.state})
        self.httpd = ThreadingHTTPServer(("127.0.0.1", 0), handler)
        self.port = self.httpd.server_address[1]
        self.thread = threading.Thread(target=self.httpd.serve_forever, daemon=True)
        self.thread.start()
        self.base_url = f"http://127.0.0.1:{self.port}/craton-repo"
        self.api_root = f"http://127.0.0.1:{self.port}"
        self.testing_key = test_key("testing-1", "testing", "os01-testing-v1")
        self.stable_key = test_key("stable-1", "stable", "os01-stable-v1")
        self.trust_keys = [trust_entry(self.testing_key), trust_entry(self.stable_key)]
        self.policy = {
            "format": 1,
            "store": {"kind": "gcs-static", "url": "https://storage.googleapis.com/craton-repo"},
            "support_days": 30,
            "allowed_licenses": ["MIT", "Public-Domain", "GPL-2.0-only", "OS01"],
        }
        self.lock = make_lock({"foo": {"version": "1.0.0", "revision": 1}})
        self.lock_file = self.write_json("packages.lock", self.lock)

    def tearDown(self) -> None:
        self.httpd.shutdown()
        self.httpd.server_close()
        self.tmp.cleanup()

    def write_json(self, name: str, data: dict) -> Path:
        path = self.base / name
        path.write_text(json.dumps(data, indent=2, sort_keys=True) + "\n", encoding="utf-8")
        return path

    def make_store(self, name: str) -> Path:
        path = self.base / name
        path.mkdir(parents=True, exist_ok=True)
        return path

    def make_repo(self, name: str, payload: bytes) -> Path:
        archive, record = make_package("foo", "1.0.0", 1, payload=payload)
        return make_local_repo(self.base / f"repo-{name}", [(archive, record)])

    def publish(
        self,
        store: Path,
        repo: Path,
        *,
        snapshot: str,
        sequence: int,
        channel: str = "testing",
        key: dict | None = None,
    ) -> dict:
        return release.publish(
            store=store,
            lock=self.lock,
            target_repos={PROFILE: repo},
            snapshot=snapshot,
            sequence=sequence,
            channel=channel,
            key=key or (self.stable_key if channel == "stable" else self.testing_key),
            trust_keys=self.trust_keys,
            policy=self.policy,
        )

    def url_kwargs(self) -> dict:
        return {"base_url": self.base_url, "bucket": "craton-repo", "api_root": self.api_root}

    def fetch(self, store: Path, channels: list[str]) -> dict:
        return gcs_store.fetch_channels(
            store=store,
            lock_path=self.lock_file,
            policy=self.policy,
            trust_keys=self.trust_keys,
            channels=channels,
            **self.url_kwargs(),
        )

    def push(self, store: Path, channel: str = "testing", token: str | None = "test-token") -> dict:
        return gcs_store.push(
            store=store,
            lock_path=self.lock_file,
            policy=self.policy,
            trust_keys=self.trust_keys,
            channel=channel,
            token=token,
            **self.url_kwargs(),
        )

    def verify(self, channel: str = "testing", **expect) -> dict:
        return gcs_store.verify_public(
            lock_path=self.lock_file,
            policy=self.policy,
            trust_keys=self.trust_keys,
            target_profile=PROFILE,
            channel=channel,
            **self.url_kwargs(),
            **expect,
        )

    def test_publish_push_verify_and_idempotent_republish(self) -> None:
        store = self.make_store("store1")
        repo = self.make_repo("a", b"payload-a\n")
        published = self.publish(store, repo, snapshot="snap-1", sequence=1)
        fetched = self.fetch(store, ["testing"])
        self.assertIsNone(fetched["channels"]["testing"][PROFILE])

        summary = self.push(store)
        self.assertEqual(summary["objects_uploaded"], 1)
        self.assertEqual(summary["snapshots_uploaded"], 3)
        self.assertEqual(summary["identities_uploaded"], 1)
        self.assertIn(PROFILE, summary["pointers_updated"])
        self.assertTrue(
            any(
                method == "POST" and auth == "Bearer test-token"
                for method, _path, auth in self.state.requests
            )
        )

        verified = self.verify(
            expect_snapshot="snap-1",
            expect_sequence=1,
            expect_release_sha256=published["release_sha256"],
        )
        self.assertEqual(verified["snapshot"], "snap-1")
        self.assertEqual(verified["current"]["sequence"], 1)
        self.assertEqual(verified["packages"], ["foo"])
        public_requests = [
            entry for entry in self.state.requests if entry[1].startswith("/craton-repo/")
        ]
        self.assertTrue(public_requests)
        self.assertTrue(all(auth is None for _m, _p, auth in public_requests))

        pointer_name = "channels/testing/x86_64/x86_64-uefi/x86_64-sysv/current"
        generation_before = self.state.objects[pointer_name]["generation"]
        again = self.push(store)
        self.assertEqual(again["objects_uploaded"], 0)
        self.assertEqual(again["objects_existing"], 1)
        self.assertEqual(again["snapshots_uploaded"], 0)
        self.assertEqual(again["snapshot_files_existing"], 3)
        self.assertEqual(again["identities_uploaded"], 0)
        self.assertEqual(again["identities_existing"], 1)
        self.assertEqual(again["pointers_updated"], {})
        self.assertEqual(again["pointers_unchanged"], [PROFILE])
        self.assertEqual(self.state.objects[pointer_name]["generation"], generation_before)

        fresh = self.make_store("fresh")
        fetched = self.fetch(fresh, ["testing"])
        self.assertEqual(fetched["channels"]["testing"][PROFILE]["snapshot"], "snap-1")
        info = release.verify_channel(
            fresh, PROFILE, "testing", self.trust_keys, self.policy
        )
        self.assertEqual(info["snapshot"], "snap-1")
        self.assertEqual(info["release_sha256"], published["release_sha256"])

    def test_push_rejects_identity_conflict_without_moving_pointer(self) -> None:
        store = self.make_store("store1")
        self.publish(store, self.make_repo("a", b"payload-a\n"), snapshot="snap-1", sequence=1)
        self.push(store)
        pointer_name = "channels/testing/x86_64/x86_64-uefi/x86_64-sysv/current"
        pointer_before = self.state.objects[pointer_name]["data"]

        store2 = self.make_store("store2")
        self.publish(store2, self.make_repo("b", b"payload-b\n"), snapshot="snap-2", sequence=2)
        with self.assertRaises(gcs_store.GcsConflictError):
            self.push(store2)
        self.assertEqual(self.state.objects[pointer_name]["data"], pointer_before)

    def test_push_rejects_tampered_existing_object(self) -> None:
        store = self.make_store("store1")
        self.publish(store, self.make_repo("a", b"payload-a\n"), snapshot="snap-1", sequence=1)
        self.push(store)
        object_names = [name for name in self.state.objects if name.startswith("objects/sha256/")]
        self.assertEqual(len(object_names), 1)
        object_name = object_names[0]
        self.state.objects[object_name]["data"] = b"tampered"
        with self.assertRaises(gcs_store.GcsConflictError):
            self.push(store)

    def test_push_precondition_rejects_concurrent_pointer_update(self) -> None:
        store = self.make_store("store1")
        self.publish(store, self.make_repo("a", b"payload-a\n"), snapshot="snap-1", sequence=1)
        self.push(store)
        store2 = self.make_store("store2")
        self.publish(store2, self.make_repo("a2", b"payload-a\n"), snapshot="snap-2", sequence=2)
        pointer_name = "channels/testing/x86_64/x86_64-uefi/x86_64-sysv/current"

        def race(name: str) -> None:
            if name == pointer_name:
                self.state.bump_generation(name)

        self.state.before_upload = race
        with self.assertRaises(gcs_store.GcsPreconditionError):
            self.push(store2)

    def test_push_rejects_sequence_rollback_against_remote(self) -> None:
        store1 = self.make_store("store1")
        self.publish(store1, self.make_repo("a", b"payload-a\n"), snapshot="snap-1", sequence=1)
        self.push(store1)
        store2 = self.make_store("store2")
        self.publish(store2, self.make_repo("a2", b"payload-a\n"), snapshot="snap-2", sequence=2)
        self.push(store2)
        with self.assertRaises(release.SequenceError):
            self.push(store1)

    def test_verify_public_rejects_tampered_object_and_pointer(self) -> None:
        store = self.make_store("store1")
        self.publish(store, self.make_repo("a", b"payload-a\n"), snapshot="snap-1", sequence=1)
        self.push(store)
        pointer_name = "channels/testing/x86_64/x86_64-uefi/x86_64-sysv/current"
        original_pointer = self.state.objects[pointer_name]["data"]
        object_name = next(
            name for name in self.state.objects if name.startswith("objects/sha256/")
        )
        original_object = self.state.objects[object_name]["data"]
        self.state.objects[object_name]["data"] = b"tampered"
        with self.assertRaises(gcs_store.GcsStoreError):
            self.verify()
        self.state.objects[object_name]["data"] = original_object

        self.state.objects[pointer_name]["data"] = original_pointer.replace(
            b"sequence=1", b"sequence=2"
        )
        with self.assertRaises(gcs_store.GcsStoreError):
            self.verify()

    def test_push_requires_token(self) -> None:
        store = self.make_store("store1")
        self.publish(store, self.make_repo("a", b"payload-a\n"), snapshot="snap-1", sequence=1)
        with self.assertRaises(gcs_store.GcsStoreError):
            self.push(store, token="")

    def test_promote_then_push_updates_stable_pointer(self) -> None:
        store = self.make_store("store1")
        repo = self.make_repo("a", b"payload-a\n")
        self.publish(store, repo, snapshot="snap-1", sequence=1)
        self.push(store)
        promoted = release.promote(
            store=store,
            snapshot="snap-1",
            sequence=1,
            channel="stable",
            key=self.stable_key,
            trust_keys=self.trust_keys,
            policy=self.policy,
        )
        self.assertEqual(promoted["snapshot"], "snap-1")
        self.push(store, channel="stable")
        verified = self.verify(channel="stable", expect_snapshot="snap-1", expect_sequence=1)
        self.assertEqual(verified["current"]["channel"], "stable")
        fetched = self.fetch(self.make_store("fresh"), ["testing", "stable"])
        self.assertEqual(fetched["channels"]["stable"][PROFILE]["snapshot"], "snap-1")
        self.assertEqual(fetched["channels"]["testing"][PROFILE]["snapshot"], "snap-1")


    def test_fetch_channels_pointer_only_skips_objects(self) -> None:
        store = self.make_store("store-ptr")
        repo = self.make_repo("a", b"payload-pointer-only\n")
        published = self.publish(store, repo, snapshot="snap-ptr", sequence=1)
        self.push(store)

        fresh = self.make_store("fresh-ptr")
        fetched = gcs_store.fetch_channels(
            store=fresh,
            lock_path=self.lock_file,
            policy=self.policy,
            trust_keys=self.trust_keys,
            channels=["testing"],
            pointer_only=True,
            **self.url_kwargs(),
        )
        self.assertEqual(fetched["channels"]["testing"][PROFILE]["sequence"], 1)
        self.assertEqual(fetched["channels"]["testing"][PROFILE]["snapshot"], "snap-ptr")
        self.assertEqual(
            fetched["channels"]["testing"][PROFILE]["release_sha256"],
            published["release_sha256"],
        )
        # Metadata hydrated, but no objects/sha256/* files downloaded.
        self.assertTrue((fresh / "snapshots" / "snap-ptr" / "release.json").is_file())
        obj_dir = fresh / "objects" / "sha256"
        self.assertFalse(obj_dir.exists() and any(obj_dir.iterdir()))

if __name__ == "__main__":
    unittest.main()
