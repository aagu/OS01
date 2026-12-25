"""Regression tests for the repository-local test CLI."""

import json
import subprocess
import tempfile
import unittest
from pathlib import Path

TEST_MANIFEST = {
    "id": "qemutests.test_os01_test_cli",
    "layer": "harness",
    "subsystem": "test-framework",
    "scenarios": ["test_framework.catalog_policy.unit"],
    "tier": "pr",
}

from tools.tests import os01_test

ROOT = Path(__file__).resolve().parents[1]


class TestCLI(unittest.TestCase):
    def invoke(self, *args):
        completed = subprocess.run(
            [ROOT / "tools/tests/os01-test", *args], cwd="/tmp",
            text=True, capture_output=True,
        )
        self.assertEqual(completed.returncode, 0, completed.stderr)
        return json.loads(completed.stdout)

    def test_lists_fs_host_cases(self):
        entries = self.invoke("list", "--layer", "host", "--subsystem", "fs", "--json")
        self.assertTrue(any(entry["id"] == "test_ext2_bmap" for entry in entries))
        self.assertTrue(all(entry["layer"] == "host" for entry in entries))

    def test_host_dry_run_selects_one_binary(self):
        result = self.invoke("run", "test_ext2_bmap", "--dry-run", "--json")
        self.assertIn("test-host-case", result["argv"])
        self.assertIn("HOST_TEST_BINARIES=test_ext2_bmap", result["argv"])

    def test_systest_uses_required_top_level_entry(self):
        result = self.invoke("run", "systest", "--dry-run", "--json")
        self.assertEqual(result["argv"][-2:], ["OS01_SYSTEST=1", "test-syscall"])

    def test_host_make_selects_registered_nested_binary(self):
        makefile = f"""TEST_BLD := build
TEST_BINS := build/nofile64/test_poll_nofile64.elf build/test_other.elf
include {ROOT}/hosttests/mk/runner.mk
$(TEST_BINS) check-registry-unique:
	@:
"""
        completed = subprocess.run(
            ["make", "-n", "-f", "-", "run-selected",
             "HOST_TEST_BINARIES=nofile64/test_poll_nofile64"],
            cwd="/tmp", input=makefile, text=True, capture_output=True,
        )
        self.assertEqual(completed.returncode, 0, completed.stderr)
        runner = completed.stdout.split("run_hosttests.py", 1)[1]
        self.assertIn("build/nofile64/test_poll_nofile64.elf", runner)
        self.assertNotIn("build/test_other.elf", runner)

    def test_qemu_subcase_uses_parent_suite(self):
        result = self.invoke("run", "phase-0.init-pid1", "--dry-run", "--json")
        self.assertIn("SUITE=phase-0", result["argv"])
        self.assertIn("OS01_QEMU_CASE=phase-0.init-pid1", result["argv"])

    def test_host_scaffold_reuses_link_group_without_replacing_source(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "hosttests/cases").mkdir(parents=True)
            entry = {"id": "test_ext2_bmap", "layer": "host",
                     "subsystem": "fs", "link": "fs-prod"}
            path = os01_test.scaffold(root, "host", "ext2_sparse", entry)
            self.assertIn("link: fs-prod", path.read_text())
            self.assertIn("TEST_MAIN()", path.read_text())
            with self.assertRaises(FileExistsError):
                os01_test.scaffold(root, "host", "ext2_sparse", entry)

    def test_scenario_can_resolve_parent_suite(self):
        result = self.invoke("show", "drivers.usb.boot.readonly", "--json")
        self.assertEqual([entry["id"] for entry in result], ["usb-x86"])
        self.assertEqual(result[0]["granularity"], "suite")

    def test_scenario_prefers_exact_selector_over_shared_source(self):
        result = self.invoke("show", "fs.poll.nofile64", "--json")
        self.assertEqual([entry["id"] for entry in result], ["test_poll_nofile64"])

    def test_qemu_scaffold_registers_a_serial_case_with_failing_evidence(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "qemutests").mkdir()
            suite = {"id": "phase-0", "kind": "suite"}
            path = os01_test.scaffold(root, "qemu", "init_banner", suite)
            source = path.read_text()
            manifest = os01_test.scan_tests.parse_manifest(source)
            self.assertEqual(manifest["id"], "phase-0.init-banner")
            self.assertEqual(manifest["suite"], "phase-0")
            self.assertIn('return ["implement this test"]', source)

    def test_host_scaffold_rejects_duplicate_id_in_a_different_source(self):
        completed = subprocess.run(
            [ROOT / "tools/tests/os01-test", "new", "host", "poll_nofile64",
             "--like", "test_ext2_bmap"], cwd="/tmp", text=True, capture_output=True,
        )
        self.assertEqual(completed.returncode, 2)
        self.assertIn("already registered", completed.stderr)
