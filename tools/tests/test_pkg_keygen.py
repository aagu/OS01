#!/usr/bin/env python3
"""Unit tests for tools/pkg/keygen.py."""

from __future__ import annotations

import contextlib
import io
import json
import stat
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PKG_DIR = ROOT / "tools" / "pkg"
if str(PKG_DIR) not in sys.path:
    sys.path.insert(0, str(PKG_DIR))

import keygen  # noqa: E402
import signing  # noqa: E402


class KeygenTests(unittest.TestCase):
    def test_generates_0600_key_without_printing_scalar(self) -> None:
        with tempfile.TemporaryDirectory(prefix="ospkg-keygen-test-") as tmp:
            out = Path(tmp) / "testing.json"
            buf = io.StringIO()
            with contextlib.redirect_stdout(buf):
                rc = keygen.main(
                    ["--channel", "testing", "--key-id", "test-key-1", "--out", str(out)]
                )
            self.assertEqual(rc, 0)
            mode = stat.S_IMODE(out.stat().st_mode)
            self.assertEqual(mode, 0o600)
            key = signing.load_private_key(out)
            self.assertEqual(key["key_id"], "test-key-1")
            self.assertEqual(key["channel"], "testing")
            stdout = buf.getvalue()
            self.assertNotIn(key["d"], stdout)
            parsed = json.loads(stdout)
            self.assertEqual(parsed["trust_entry"]["public_key"], key["public_key"])
            self.assertNotIn("d", parsed["trust_entry"])

    def test_refuses_overwrite_without_force(self) -> None:
        with tempfile.TemporaryDirectory(prefix="ospkg-keygen-test-") as tmp:
            out = Path(tmp) / "k.json"
            keygen.generate_key_file(key_id="k1", channel="stable", out_path=out)
            original = out.read_bytes()
            with self.assertRaises(keygen.KeygenError):
                keygen.generate_key_file(key_id="k1", channel="stable", out_path=out)
            self.assertEqual(out.read_bytes(), original)
            keygen.generate_key_file(
                key_id="k1", channel="stable", out_path=out, force=True
            )
            self.assertNotEqual(out.read_bytes(), original)

    def test_update_trust_replaces_matching_key_and_rejects_channel_mismatch(self) -> None:
        with tempfile.TemporaryDirectory(prefix="ospkg-keygen-test-") as tmp:
            trust_path = Path(tmp) / "trust.json"
            old = signing.generate_private_key("os01-testing-1", "testing")
            trust_path.write_text(
                json.dumps(
                    {
                        "format": 1,
                        "keys": [
                            {
                                "alg": old["alg"],
                                "channel": "testing",
                                "key_id": "os01-testing-1",
                                "public_key": old["public_key"],
                            }
                        ],
                    }
                )
                + "\n",
                encoding="utf-8",
            )
            out = Path(tmp) / "new-testing.json"
            res = keygen.generate_key_file(
                key_id="os01-testing-1",
                channel="testing",
                out_path=out,
                update_trust=trust_path,
            )
            self.assertTrue(res["replaced"])
            new_key = signing.load_private_key(out)
            entries = signing.load_trust(trust_path)
            self.assertEqual(len(entries), 1)
            self.assertEqual(entries[0]["public_key"], new_key["public_key"])
            self.assertNotEqual(entries[0]["public_key"], old["public_key"])

            with self.assertRaises(keygen.KeygenError):
                keygen.generate_key_file(
                    key_id="os01-testing-1",
                    channel="stable",
                    out_path=Path(tmp) / "bad.json",
                    update_trust=trust_path,
                )


if __name__ == "__main__":
    unittest.main()
