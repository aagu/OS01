#!/usr/bin/env python3
"""Isolation/selection acceptance test for scoped host tests.

Runs the scoped entry points in a source copy that has no submodule content,
an empty cache and network blocked/shims installed.  Asserts that only the
selected cases' dependencies enter the graph: no downloader runs, no target
sysroot is published, and optional directories stay untouched.
"""

from __future__ import annotations

import configparser
import os
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SUBMODULE_DIRS = [
    "thirdpart/posix-uefi",
    "thirdpart/busybox-1.36.1",
    "thirdpart/lwip",
    "thirdpart/mbedtls",
    "thirdpart/doomgeneric",
    "thirdpart/dropbear",
    "thirdpart/zstd",
    "thirdpart/lz4",
    "thirdpart/tinycc",
    "thirdpart/dte",
]
OPTIONAL_DIRS = SUBMODULE_DIRS + ["thirdpart/sqlite3"]


def _copy_no_submodules(dst: Path) -> None:
    out = subprocess.run(
        ["git", "-C", str(ROOT), "ls-files", "-z", "--cached", "--others", "--exclude-standard"],
        check=True,
        capture_output=True,
    )
    for raw in out.stdout.split(b"\0"):
        if not raw:
            continue
        rel = raw.decode("utf-8")
        src = ROOT / rel
        if not src.exists() or src.is_dir():
            continue
        target = dst / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        if src.is_symlink():
            os.symlink(os.readlink(src), target)
        else:
            shutil.copy2(src, target)
    for rel in SUBMODULE_DIRS:
        (dst / rel).mkdir(parents=True, exist_ok=True)
    # No thirdparty artifacts or caches from the caller tree.
    for skip in ("build", "test-results"):
        path = dst / skip
        if path.exists():
            shutil.rmtree(path)


def _snapshot_optional(root: Path) -> dict[str, list[str]]:
    snap: dict[str, list[str]] = {}
    for rel in OPTIONAL_DIRS:
        path = root / rel
        if not path.exists():
            snap[rel] = ["<absent>"]
        elif path.is_dir():
            snap[rel] = sorted(str(p.relative_to(path)) for p in path.rglob("*"))
        else:
            snap[rel] = ["<file>"]
    return snap


def _write_downloader_shims(bin_dir: Path, marker: Path) -> None:
    bin_dir.mkdir(parents=True, exist_ok=True)
    for name in ("curl", "wget"):
        path = bin_dir / name
        path.write_text(
            "#!/bin/sh\n"
            f"echo {name} >> \"{marker}\"\n"
            "exit 111\n",
            encoding="utf-8",
        )
        path.chmod(0o755)


class ScopedTestExecution(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.tmp = tempfile.TemporaryDirectory(prefix="os01-test-scope-")
        cls.base = Path(cls.tmp.name)
        cls.src = cls.base / "src"
        cls.src.mkdir()
        _copy_no_submodules(cls.src)
        cls.home = cls.base / "home"
        cls.cache = cls.base / "cache"
        cls.home.mkdir()
        cls.cache.mkdir()
        cls.marker = cls.base / "downloader.marker"
        cls.shim_dir = cls.base / "shims"
        _write_downloader_shims(cls.shim_dir, cls.marker)
        # Make any accidental downloader invocation fail immediately and
        # record it; the real fetch script must not even be executed.
        fetch = cls.src / "scripts" / "fetch_sqlite3.py"
        fetch.write_text(
            "#!/usr/bin/env python3\n"
            "import os, pathlib, sys\n"
            "pathlib.Path(os.environ['OS01_TEST_DOWNLOADER_MARKER']).write_text('fetch_sqlite3.py')\n"
            "sys.exit(111)\n",
            encoding="utf-8",
        )
        cls.env = os.environ.copy()
        cls.env.update(
            {
                "HOME": str(cls.home),
                "XDG_CACHE_HOME": str(cls.cache),
                "OS01_TEST_DOWNLOADER_MARKER": str(cls.marker),
                "PATH": f"{cls.shim_dir}:{os.environ.get('PATH', '')}",
                "http_proxy": "http://127.0.0.1:9",
                "https_proxy": "http://127.0.0.1:9",
                "HTTP_PROXY": "http://127.0.0.1:9",
                "HTTPS_PROXY": "http://127.0.0.1:9",
                "HOST_TEST_JOBS": "4",
            }
        )
        cls.optional_before = _snapshot_optional(cls.src)

    @classmethod
    def tearDownClass(cls) -> None:
        cls.tmp.cleanup()

    def _run(self, *args: str, timeout: int = 900) -> subprocess.CompletedProcess:
        proc = subprocess.run(
            list(args),
            cwd=self.src,
            env=self.env,
            capture_output=True,
            text=True,
            timeout=timeout,
        )
        return proc

    def _assert_no_side_effects(self, label: str) -> None:
        self.assertFalse(self.marker.exists(), f"{label}: a downloader ran: {self.marker}")
        build = self.src / "build"
        self.assertFalse((self.src / "sysroot").exists(), f"{label}: root sysroot symlink created")
        if build.exists():
            for profile in build.iterdir():
                if not profile.is_dir():
                    continue
                self.assertFalse((profile / "sysroot").exists(), f"{label}: target sysroot created")
                self.assertFalse((profile / "sysroot-generations").exists(), f"{label}: sysroot generation created")
                stamps = profile / "stamps"
                self.assertFalse((stamps / "sysroot.stamp").exists(), f"{label}: sysroot stamp created")
                self.assertFalse((stamps / "sqlite3-fetch.stamp").exists(), f"{label}: sqlite3 fetch stamp created")
                thirdparty = profile / "thirdparty"
                if thirdparty.exists():
                    touched = sorted(p.name for p in thirdparty.iterdir()
                                     if p.name.startswith(("mbedtls", "zstd", "lz4", "sqlite3", "dte", "lwip", "busybox", "doom", "dropbear", "tinycc")))
                    self.assertEqual(touched, [], f"{label}: optional thirdparty stages touched: {touched}")
        self.assertEqual(_snapshot_optional(self.src), self.optional_before,
                         f"{label}: optional source directories were modified")

    def test_scope_core_host_tests(self) -> None:
        proc = self._run("make", "test-host", "SCOPE=core", "OFFLINE=1")
        self.assertEqual(proc.returncode, 0, f"stdout:\n{proc.stdout}\nstderr:\n{proc.stderr}")
        match = re.search(r"\[run_hosttests\] (\d+) binary\(ies\) run, overall exit 0", proc.stdout)
        self.assertIsNotNone(match, proc.stdout[-2000:])
        self.assertGreater(int(match.group(1)), 0)
        self._assert_no_side_effects("SCOPE=core")

    def test_single_host_case(self) -> None:
        proc = self._run("make", "test-host-case", "HOST_TEST_BINARIES=test_bootinfo_abi", "OFFLINE=1", timeout=180)
        self.assertEqual(proc.returncode, 0, f"stdout:\n{proc.stdout}\nstderr:\n{proc.stderr}")
        match = re.search(r"\[run_hosttests\] (\d+) binary\(ies\) run, overall exit 0", proc.stdout)
        self.assertIsNotNone(match, proc.stdout[-2000:])
        self.assertGreater(int(match.group(1)), 0)
        self.assertIn("PASS: test_bootinfo_abi", proc.stdout)
        self._assert_no_side_effects("test-host-case")

    def test_static_case_syscall_boundary(self) -> None:
        proc = self._run("make", "test-static", "CASE=syscall-boundary", timeout=180)
        self.assertEqual(proc.returncode, 0, f"stdout:\n{proc.stdout}\nstderr:\n{proc.stderr}")
        self.assertIn("PASS: syscall-boundary", proc.stdout)
        logs = list((self.src / "build").glob("*/logs/tests/syscall-boundary/*"))
        self.assertGreater(len(logs), 0, "static audit produced no run archive")
        self._assert_no_side_effects("test-static")

    def test_missing_gui_dependency_reports_case_and_chain(self) -> None:
        shutil.rmtree(self.src / "libgui")
        proc = self._run("make", "test-host", "SCOPE=gui", "OFFLINE=1", timeout=60)
        self.assertNotEqual(proc.returncode, 0, proc.stdout)
        output = proc.stdout + proc.stderr
        self.assertIn("test_gui_platform", output)
        self.assertIn("path:libgui", output)
        self.assertIn("dependency chain", output)
        self.assertIn("scope=gui", output)


if __name__ == "__main__":
    unittest.main(verbosity=2)
