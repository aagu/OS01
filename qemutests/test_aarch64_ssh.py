#!/usr/bin/env python3
"""Harness tests for the aarch64 SSH QEMU acceptance runner."""

from __future__ import annotations

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

TEST_MANIFEST = {
    "id": "test_aarch64_ssh",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["test_framework.aarch64_ssh.unit", "net.ssh.aarch64_login"],
}

from qemutests.aarch64_ssh_e2e import (  # noqa: E402
    inject_authorized_keys_slice,
    validate_evidence,
)


PUBKEY = "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIGkgW5C96CHeOb1M5MMJaPwHNjL8NpQpS7KY3y7S1NGD os01-test\n"


def good_evidence() -> dict:
    return {
        "profile": "aarch64-clang",
        "port": 2222,
        "source_image_precheck": {
            "dropbear_present": True,
            "authorized_keys_present": False,
            "host_key_present": False,
        },
        "image_sha256_before": "a" * 64,
        "image_sha256_after": "a" * 64,
        "steps": {
            "login": {"rc": 0, "stdout": "SSH_OK\n", "stderr": ""},
            "shell_arch": {
                "rc": 0,
                "stdout": "SSH_SH_OK\nSSH_SH_SUB_OK\nLinux OS01 6.0 aarch64\n",
                "stderr": "",
            },
            "pid1": {
                "rc": 0,
                "stdout": "Name:\tinit\nPid:\t1\n",
                "stderr": "",
            },
            "runtime_hostkey": {
                "rc": 0,
                "stdout": "-rw------- 1 root root 83 /etc/dropbear/dropbear_ed25519_host_key\nHOSTKEY_OK\n",
                "stderr": "",
            },
            "inittab": {
                "rc": 0,
                "stdout": "dropbear_dir:sysinit:/bin/mkdir /etc/dropbear\nsshd:once:/bin/dropbear -R -F\n",
                "stderr": "",
            },
        },
    }


class ValidatorTests(unittest.TestCase):
    def test_good_evidence_passes(self):
        self.assertEqual(validate_evidence(good_evidence()), [])

    def test_missing_login_fails(self):
        ev = good_evidence()
        ev["steps"]["login"]["rc"] = 255
        errors = validate_evidence(ev)
        self.assertTrue(any("login" in e for e in errors), errors)

    def test_missing_shell_marker_fails(self):
        ev = good_evidence()
        ev["steps"]["shell_arch"]["stdout"] = "SSH_SH_OK\n"
        errors = validate_evidence(ev)
        self.assertTrue(any("shell_arch" in e for e in errors), errors)

    def test_missing_aarch64_arch_fails(self):
        ev = good_evidence()
        ev["steps"]["shell_arch"]["stdout"] = "SSH_SH_OK\nSSH_SH_SUB_OK\nLinux x86_64\n"
        errors = validate_evidence(ev)
        self.assertTrue(any("shell_arch" in e for e in errors), errors)

    def test_bad_pid1_fails(self):
        ev = good_evidence()
        ev["steps"]["pid1"]["stdout"] = "Name:\tbash\nPid:\t7\n"
        errors = validate_evidence(ev)
        self.assertTrue(any("pid1" in e for e in errors), errors)

    def test_runtime_hostkey_missing_fails(self):
        ev = good_evidence()
        ev["steps"]["runtime_hostkey"]["stdout"] = "missing\n"
        errors = validate_evidence(ev)
        self.assertTrue(any("runtime_hostkey" in e for e in errors), errors)

    def test_credentials_in_source_image_fails(self):
        ev = good_evidence()
        ev["source_image_precheck"]["authorized_keys_present"] = True
        errors = validate_evidence(ev)
        self.assertTrue(any("authorized_keys" in e for e in errors), errors)

    def test_image_hash_change_fails(self):
        ev = good_evidence()
        ev["image_sha256_after"] = "b" * 64
        errors = validate_evidence(ev)
        self.assertTrue(any("digest" in e or "sha256" in e for e in errors), errors)


class InjectTests(unittest.TestCase):
    def test_inject_authorized_keys_slice(self):
        from qemutests.harness.disk_inspect import find_e2fsprogs_tool

        mke2fs = find_e2fsprogs_tool("mke2fs")
        debugfs = find_e2fsprogs_tool("debugfs")
        with tempfile.TemporaryDirectory(prefix="os01-ssh-ext2-") as td:
            td = Path(td)
            root = td / "root"
            root.mkdir()
            image = td / "slice.ext2"
            subprocess.run(
                [mke2fs, "-q", "-t", "ext2", "-b", "1024", "-d", str(root), str(image), "2048"],
                check=True,
            )
            inject_authorized_keys_slice(image, PUBKEY)
            out = td / "ak"
            subprocess.run(
                [debugfs, "-R", f"dump /root/.ssh/authorized_keys {out}", str(image)],
                check=True,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
            self.assertEqual(out.read_text(), PUBKEY)
            stat = subprocess.run(
                [debugfs, "-R", "stat /root/.ssh/authorized_keys", str(image)],
                capture_output=True,
                text=True,
                check=True,
            ).stdout
            self.assertIn("Mode:  0600", stat)


if __name__ == "__main__":
    unittest.main()
