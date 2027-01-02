#!/usr/bin/env python3
"""Unit tests for shared stdlib helpers in tools/pkg/_common.py (OSPKG-4)."""

from __future__ import annotations

import datetime as dt
import json
import os
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.pkg import _common  # noqa: E402


class CustomTestError(RuntimeError):
    pass


class CommonHelpersTest(unittest.TestCase):
    def test_sha256_bytes_and_file_match(self) -> None:
        payload = b"os01-common-helper-payload" * 128
        with tempfile.TemporaryDirectory() as td:
            p = Path(td) / "blob.bin"
            p.write_bytes(payload)
            self.assertEqual(_common.sha256_bytes(payload), _common.sha256_file(p))

    def test_canonical_json_bytes_sorted_compact(self) -> None:
        raw = _common.canonical_json_bytes({"b": 1, "a": [2, 3]})
        self.assertEqual(raw, b'{"a":[2,3],"b":1}')

    def test_atomic_write_replaces_and_sets_mode(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            target = Path(td) / "nested" / "file.bin"
            _common.atomic_write(target, b"first", mode=0o600)
            self.assertEqual(target.read_bytes(), b"first")
            self.assertEqual(target.stat().st_mode & 0o777, 0o600)
            _common.atomic_write(target, b"second", mode=0o644)
            self.assertEqual(target.read_bytes(), b"second")
            self.assertEqual(target.stat().st_mode & 0o777, 0o644)
            leftovers = [p for p in target.parent.iterdir() if p.name.endswith(".tmp")]
            self.assertEqual(leftovers, [])

    def test_parse_rfc3339_utc(self) -> None:
        parsed = _common.parse_rfc3339("2026-12-31T23:59:59Z")
        self.assertEqual(parsed, dt.datetime(2026, 12, 31, 23, 59, 59, tzinfo=dt.timezone.utc))
        offset = _common.parse_rfc3339("2026-12-31T18:59:59-05:00")
        self.assertEqual(offset, parsed)

    def test_resolve_store_url_precedence_and_env(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            policy = Path(td) / "release-policy.json"
            policy.write_text(json.dumps({"store": {"url": "https://example.test/store/"}}), encoding="utf-8")

            self.assertEqual(
                _common.resolve_store_url(policy, "https://explicit.test/x/"),
                "https://explicit.test/x",
            )
            self.assertEqual(
                _common.resolve_store_url(policy),
                "https://example.test/store",
            )

            old_no_remote = os.environ.get("OS01_PKG_NO_REMOTE")
            old_store = os.environ.get("OS01_PKG_STORE_URL")
            try:
                os.environ["OS01_PKG_STORE_URL"] = "https://env.test/store/"
                os.environ.pop("OS01_PKG_NO_REMOTE", None)
                self.assertEqual(
                    _common.resolve_store_url(policy, honor_env=True),
                    "https://env.test/store",
                )
                # honor_env=False ignores env override and uses policy
                self.assertEqual(
                    _common.resolve_store_url(policy, honor_env=False),
                    "https://example.test/store",
                )
                os.environ["OS01_PKG_NO_REMOTE"] = "1"
                self.assertIsNone(_common.resolve_store_url(policy, honor_env=True))
            finally:
                if old_no_remote is None:
                    os.environ.pop("OS01_PKG_NO_REMOTE", None)
                else:
                    os.environ["OS01_PKG_NO_REMOTE"] = old_no_remote
                if old_store is None:
                    os.environ.pop("OS01_PKG_STORE_URL", None)
                else:
                    os.environ["OS01_PKG_STORE_URL"] = old_store

            missing = Path(td) / "missing.json"
            self.assertIsNone(_common.resolve_store_url(missing, allow_missing=True))
            with self.assertRaises(CustomTestError):
                _common.resolve_store_url(missing, error_cls=CustomTestError)

    def test_load_image_set_validation(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            d = Path(td)
            (d / "base.json").write_text(json.dumps({"roots": ["init", "sh"]}), encoding="utf-8")
            loaded = _common.load_image_set("base", d, error_cls=CustomTestError)
            self.assertEqual(loaded["roots"], ["init", "sh"])
            self.assertTrue(loaded["require_init"])
            self.assertFalse(loaded["allow_test_payload"])
            self.assertEqual(loaded["command_providers"], {})

            (d / "dup.json").write_text(json.dumps({"roots": ["init", "init"]}), encoding="utf-8")
            with self.assertRaises(CustomTestError):
                _common.load_image_set("dup", d, error_cls=CustomTestError)

            (d / "bad_flag.json").write_text(
                json.dumps({"roots": ["init"], "require_init": "yes"}), encoding="utf-8"
            )
            with self.assertRaises(CustomTestError):
                _common.load_image_set("bad_flag", d, error_cls=CustomTestError)


    def test_packaging_revision_helpers(self) -> None:
        self.assertEqual(_common.validate_packaging_revision({}, "busybox"), 0)
        self.assertEqual(
            _common.validate_packaging_revision({"packaging_revision": 2}, "busybox"), 2
        )
        with self.assertRaises(ValueError):
            _common.validate_packaging_revision({"revision": 1}, "busybox")
        with self.assertRaises(ValueError):
            _common.validate_packaging_revision({"packaging_revision": -1}, "busybox")
        with self.assertRaises(ValueError):
            _common.validate_packaging_revision({"packaging_revision": True}, "busybox")

        self.assertEqual(_common.effective_revision(3, 2), 5)
        self.assertEqual(_common.upstream_revision_from_effective(5, 2), 3)
        with self.assertRaises(ValueError):
            _common.upstream_revision_from_effective(2, 2)

        with tempfile.TemporaryDirectory() as td:
            ext_path = Path(td) / "external.json"
            ext_path.write_text(
                json.dumps(
                    {
                        "packages": {
                            "busybox": {"package": "busybox", "packaging_revision": 1},
                            "curl-bin": {"package": "curl", "packaging_revision": 2},
                            "curl-dev": {"package": "curl", "packaging_revision": 0},
                        }
                    }
                ),
                encoding="utf-8",
            )
            revs = _common.load_external_packaging_revisions(ext_path)
            self.assertEqual(revs, {"busybox": 1, "curl-bin": 2, "curl-dev": 0})
            omap = _common.load_external_package_output_map(ext_path)
            self.assertEqual(omap, {"busybox": ["busybox"], "curl": ["curl-bin", "curl-dev"]})


if __name__ == "__main__":
    unittest.main()
