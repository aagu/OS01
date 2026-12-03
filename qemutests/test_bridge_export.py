#!/usr/bin/env python3
"""Reconciliation tests for tools/tests/export_legacy_bridge.py and config/test-bridge.json."""

from __future__ import annotations

import json
from pathlib import Path
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[1]

TEST_MANIFEST = {
    "id": "test_bridge_export",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": [],
}

SPECIAL_ZERO_BIN_IDS = frozenset({
    "test_gui_focus",
    "test_gui_widget_appearance",
    "test_gui_widget_event",
    "test_gui_widget_layout",
    "test_monitor_procfs",
    "test_socket_net_readiness",
    "test_pmm_boot_reservation",
})


class BridgeExportTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        bridge_file = ROOT / "config" / "test-bridge.json"
        cls.bridge = json.loads(bridge_file.read_text(encoding="utf-8"))
        cls.entries = cls.bridge["entries"]
        cls.by_kind: dict[str, list[dict]] = {}
        for item in cls.entries:
            cls.by_kind.setdefault(item["kind"], []).append(item)

    @staticmethod
    def _catalog_suites() -> dict[str, dict]:
        catalog = json.loads((ROOT / "config" / "test-catalog.json").read_text(encoding="utf-8"))
        return {e["id"]: e for e in catalog["entries"] if e.get("kind") == "suite"}

    def test_schema_uniqueness_and_sources(self) -> None:
        self.assertEqual(self.bridge["schema_version"], 1)
        seen_ids: set[str] = set()
        for entry in self.entries:
            tid = entry["id"]
            self.assertNotIn(tid, seen_ids, msg=f"duplicate id in bridge: {tid}")
            seen_ids.add(tid)
            src = entry["source"]
            self.assertTrue((ROOT / src).is_file(), msg=f"missing source for {tid}: {src}")

    def test_host_test_anomalies_recorded(self) -> None:
        host_entries = {e["id"]: e for e in self.by_kind["host_test"]}
        # 231 original bridge host_test entries, minus 4 migrated to
        # @os01-test (Tasks 12 & 13) and minus test_gic_marker_lines,
        # whose whole host case was deleted once the real serial evidence
        # replaced its source scan.
        self.assertEqual(len(host_entries), 226)

        # (a) test_user_vm backfilled
        self.assertIn("test_user_vm", host_entries)
        self.assertEqual(host_entries["test_user_vm"]["source"], "hosttests/cases/test_user_vm.c")

        # (b) sched_charge multi-binary expansion, variants NOT standalone
        self.assertNotIn("test_aarch64_sched_charge_aarch64", host_entries)
        self.assertNotIn("test_aarch64_sched_charge_x86", host_entries)
        self.assertEqual(
            host_entries["test_aarch64_sched_charge"]["binaries"],
            ["test_aarch64_sched_charge_aarch64", "test_aarch64_sched_charge_x86"],
        )

        # (c) 7 special-target host tests have empty binaries and protocol-or-legacy acceptance
        for sid in SPECIAL_ZERO_BIN_IDS:
            self.assertEqual(host_entries[sid]["binaries"], [], msg=sid)
            self.assertEqual(host_entries[sid]["acceptance"], "protocol-or-legacy", msg=sid)

        # (d) 4 source exceptions
        self.assertEqual(host_entries["test_runtime_udivti3"]["source"], "runtime/selftest/test_udivti3.c")
        self.assertEqual(
            host_entries["test_syscall_dispatch_subset"]["source"],
            "hosttests/cases/test_syscall_dispatch.c",
        )
        self.assertEqual(host_entries["test_user_log_off"]["source"], "hosttests/cases/test_user_log.c")
        self.assertEqual(host_entries["test_poll_nofile64"]["source"], "hosttests/cases/test_poll_capacity.c")

    def test_suite_entries_match_catalog_tsv(self) -> None:
        cat_proc = subprocess.run(
            ["make", "-s", "--no-print-directory", "print-test-catalog"],
            cwd=ROOT,
            capture_output=True,
            text=True,
            check=True,
        )
        tsv_rows = [line.split("\t") for line in cat_proc.stdout.splitlines() if line.strip()]
        suite_entries = self._catalog_suites()
        self.assertEqual(len(suite_entries), len(tsv_rows))
        for row in tsv_rows:
            sid = row[0]
            self.assertIn(sid, suite_entries)
            self.assertEqual(suite_entries[sid]["tier"], row[9])
            self.assertEqual(suite_entries[sid]["timeout_s"], int(row[6]))

    def test_bridge_holds_no_suite_rows(self) -> None:
        # The suite table moved into @os01-test source metadata
        # (qemutests/suites.py).  The bridge only shrinks, so it must not
        # carry a suite row any more, and every suite the catalog exposes
        # must be a scanned entry.
        self.assertNotIn("suite", self.by_kind)
        suite_entries = self._catalog_suites()
        self.assertTrue(suite_entries, "catalog must carry the migrated suite rows")
        for sid, entry in suite_entries.items():
            self.assertNotIn("origin", entry, msg=sid)
            self.assertEqual(entry["source"], "qemutests/suites.py", msg=sid)

    def test_harness_modules_migrated_to_manifests(self) -> None:
        harness_entries = self.by_kind.get("harness_module", [])
        self.assertEqual(len(harness_entries), 0)


if __name__ == "__main__":
    unittest.main()
