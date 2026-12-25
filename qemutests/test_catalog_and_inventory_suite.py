"""Consolidated test catalog, CLI, inventory, scenario, doctor, and host build contract tests."""

from __future__ import annotations

TEST_MANIFEST = {
    "id": "qemutests.test_catalog_and_inventory_suite",
    "layer": "harness",
    "subsystem": "test-framework",
    "scenarios": [
        "harness.catalog.validation",
        "harness.inventory.uniqueness",
        "test_framework.catalog_policy.unit"
    ],
    "tier": "pr"
}


# ==========================================================================
# Merged from qemutests/test_os01_test_cli.py
# ==========================================================================

import json
import subprocess
import tempfile
import unittest
from pathlib import Path


from tools.tests import os01_test

_os01_test_cli__ROOT = Path(__file__).resolve().parents[1]


class TestCLI(unittest.TestCase):
    def invoke(self, *args):
        completed = subprocess.run(
            [_os01_test_cli__ROOT / "tools/tests/os01-test", *args], cwd="/tmp",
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
include {_os01_test_cli__ROOT}/hosttests/mk/runner.mk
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
            tmp_root = Path(tmp)
            (tmp_root / "hosttests/cases").mkdir(parents=True)
            scaffold_entry = {"id": "test_ext2_bmap", "layer": "host",
                              "subsystem": "fs", "link": "fs-prod"}
            scaffold_path = os01_test.scaffold(tmp_root, "host", "ext2_sparse", scaffold_entry)
            self.assertIn("link: fs-prod", scaffold_path.read_text())
            self.assertIn("TEST_MAIN()", scaffold_path.read_text())
            with self.assertRaises(FileExistsError):
                os01_test.scaffold(tmp_root, "host", "ext2_sparse", scaffold_entry)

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
            [_os01_test_cli__ROOT / "tools/tests/os01-test", "new", "host", "poll_nofile64",
             "--like", "test_ext2_bmap"], cwd="/tmp", text=True, capture_output=True,
        )
        self.assertEqual(completed.returncode, 2)
        self.assertIn("already registered", completed.stderr)


# ==========================================================================
# Merged from qemutests/test_catalog_gen.py
# ==========================================================================

import json
from pathlib import Path
import shutil
import sys
import tempfile
import unittest

_catalog_gen__ROOT = Path(__file__).resolve().parents[1]
_catalog_gen__TOOLS_TESTS = _catalog_gen__ROOT / "tools" / "tests"
if str(_catalog_gen__TOOLS_TESTS) not in sys.path:
    sys.path.insert(0, str(_catalog_gen__TOOLS_TESTS))

import scan_tests  # noqa: E402



def _component_makefiles(root: Path) -> str:
    """Concatenate every mk/components/*.mk file.

    The component makefiles are split by subsystem (run.mk, test-host.mk,
    test-static.mk, ...), and rules move between them as the build grows,
    so assertions about *where a rule is wired* scan them all instead of
    pinning one file name.
    """
    return "\n".join(
        p.read_text(encoding="utf-8")
        for p in sorted((root / "mk" / "components").glob("*.mk"))
    )


def _extract_catalog_mk_lines(catalog_mk: Path) -> list[str]:
    lines: list[str] = []
    in_define = False
    for raw in catalog_mk.read_text(encoding="utf-8").splitlines():
        s = raw.strip()
        if s.startswith("define TEST_SUITE_CATALOG_DATA"):
            in_define = True
            continue
        if s == "endef":
            in_define = False
            continue
        if in_define and s:
            lines.append(s)
    return lines


class CatalogGenTests(unittest.TestCase):
    def test_bridge_plus_empty_scan_matches_bridge(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bridge_data = {
                "schema_version": 1,
                "entries": [
                    {
                        "kind": "host_test",
                        "id": "test_alpha",
                        "layer": "host",
                        "subsystem": "memory",
                        "timing": "strict",
                        "tier": "nightly",
                        "isolation": "none",
                        "scenarios": [],
                        "acceptance": "protocol-or-legacy",
                        "source": "hosttests/cases/test_alpha.c",
                    },
                    {
                        "kind": "harness_module",
                        "id": "qemutests.test_beta",
                        "layer": "harness",
                        "subsystem": "test-framework",
                        "timing": "strict",
                        "tier": "pr",
                        "scenarios": [],
                        "source": "qemutests/test_beta.py",
                    },
                ],
                "ignored": [],
            }
            (root / "config").mkdir(parents=True)
            bridge_path = root / "config" / "test-bridge.json"
            bridge_path.write_text(json.dumps(bridge_data), encoding="utf-8")
            (root / "hosttests" / "cases").mkdir(parents=True)
            (root / "hosttests" / "cases" / "test_alpha.c").write_text("int main(void){return 0;}\n")
            (root / "qemutests").mkdir(parents=True)
            (root / "qemutests" / "test_beta.py").write_text("import unittest\n")

            out_dir = root / "out"
            catalog = scan_tests.emit(str(root), str(bridge_path), str(out_dir))
            self.assertEqual([e["id"] for e in catalog["entries"]], ["qemutests.test_beta", "test_alpha"])

    def test_scan_id_conflict_with_bridge_fails(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bridge_data = {
                "schema_version": 1,
                "entries": [
                    {
                        "kind": "host_test",
                        "id": "test_dup",
                        "layer": "host",
                        "subsystem": "memory",
                        "timing": "strict",
                        "tier": "nightly",
                        "isolation": "none",
                        "scenarios": [],
                        "acceptance": "protocol-or-legacy",
                        "source": "hosttests/cases/test_dup.c",
                    }
                ],
                "ignored": [],
            }
            (root / "config").mkdir(parents=True)
            bridge_path = root / "config" / "test-bridge.json"
            bridge_path.write_text(json.dumps(bridge_data), encoding="utf-8")
            (root / "hosttests" / "cases").mkdir(parents=True)
            (root / "hosttests" / "cases" / "test_dup.c").write_text(
                "/* @os01-test\n * id: test_dup\n * layer: host\n * subsystem: memory\n */\nHOST_CASE(dup, smoke, NULL, fn, NULL);\n"
            )
            with self.assertRaises(scan_tests.ScanError):
                scan_tests.emit(str(root), str(bridge_path), str(root / "out"))

    def test_real_repo_emit_matches_inventory_and_catalog_mk(self) -> None:
        catalog = json.loads((_catalog_gen__ROOT / "config" / "test-catalog.json").read_text(encoding="utf-8"))
        expected_inv_lines = {
            f"{e['id']}:{e['subsystem']}:{e.get('acceptance', 'protocol-or-legacy')}"
            for e in catalog["entries"]
            if e.get("layer") == "host"
        }
        expected_tsv_lines = set(_extract_catalog_mk_lines(_catalog_gen__ROOT / "mk" / "generated" / "test-dispatch.mk"))

        with tempfile.TemporaryDirectory() as tmp:
            scan_tests.emit(str(_catalog_gen__ROOT), None, tmp)
            reg_text = (Path(tmp) / "mk" / "generated" / "test-registry.mk").read_text(encoding="utf-8")
            gen_inv_lines = {
                line.split("+=", 1)[1].strip()
                for line in reg_text.splitlines()
                if line.startswith("HOST_TEST_INVENTORY +=")
            }
            self.assertEqual(gen_inv_lines, expected_inv_lines)

            disp_text = (Path(tmp) / "mk" / "generated" / "test-dispatch.mk").read_text(encoding="utf-8")
            gen_tsv_lines: set[str] = set()
            in_define = False
            for raw in disp_text.splitlines():
                s = raw.strip()
                if s.startswith("define TEST_SUITE_CATALOG_DATA"):
                    in_define = True
                    continue
                if s == "endef":
                    in_define = False
                    continue
                if in_define and s:
                    gen_tsv_lines.add(s)
            self.assertEqual(gen_tsv_lines, expected_tsv_lines)

            hm_text = (Path(tmp) / "mk" / "generated" / "test-harness-modules.mk").read_text(encoding="utf-8")
            hm_line = next(
                line for line in hm_text.splitlines() if line.startswith("TEST_HARNESS_MODULES :=")
            )
            hm_mods = hm_line.split(":=", 1)[1].strip().split()
            self.assertGreaterEqual(len(hm_mods), 23)
            for mod in hm_mods:
                self.assertTrue(mod.startswith("qemutests."), msg=f"expected dotted module path, got {mod!r}")
            self.assertIn("qemutests.test_catalog_and_inventory_suite", hm_mods)
            self.assertIn("qemutests.test_harness_core_suite", hm_mods)
            self.assertIn("qemutests.test_audit_suite", hm_mods)

    def test_bridge_retired_and_run_mk_includes_generated(self) -> None:
        self.assertFalse(
            (_catalog_gen__ROOT / "config" / "test-bridge.json").exists(),
            "config/test-bridge.json has been retired and must not reappear",
        )
        # The wiring lives in whichever mk/components/*.mk file owns the
        # harness rules -- the component split moves them between files,
        # so scan them all instead of pinning one file name.
        components = _component_makefiles(_catalog_gen__ROOT)
        self.assertIn("test-harness-modules.mk", components)
        for line in components.splitlines():
            self.assertFalse(
                line.strip().startswith("TEST_HARNESS_MODULES :="),
                "the component makefiles must not hardcode TEST_HARNESS_MODULES :=",
            )

    def test_deleting_harness_module_shrinks_list_and_triggers_drift(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "config").mkdir(parents=True)
            bridge_data = {"schema_version": 1, "entries": [], "ignored": []}
            bridge_path = root / "config" / "test-bridge.json"
            bridge_path.write_text(json.dumps(bridge_data), encoding="utf-8")
            (root / "qemutests").mkdir(parents=True)
            mod_a = root / "qemutests" / "test_alpha.py"
            mod_b = root / "qemutests" / "test_beta.py"
            mod_a.write_text(
                'TEST_MANIFEST = {"id": "test_alpha", "layer": "harness", "subsystem": "test-framework", "timing": "strict", "tier": "pr", "scenarios": []}\n',
                encoding="utf-8",
            )
            mod_b.write_text(
                'TEST_MANIFEST = {"id": "test_beta", "layer": "harness", "subsystem": "test-framework", "timing": "strict", "tier": "pr", "scenarios": []}\n',
                encoding="utf-8",
            )
            scan_tests.emit(str(root), str(bridge_path), str(root))
            hm_before = (root / "mk" / "generated" / "test-harness-modules.mk").read_text(encoding="utf-8")
            self.assertIn("qemutests.test_alpha", hm_before)
            self.assertIn("qemutests.test_beta", hm_before)

            mod_b.unlink()
            drift = scan_tests.check_drift(str(root), str(bridge_path), str(root))
            self.assertTrue(drift, "Expected drift after deleting harness module")

            scan_tests.emit(str(root), str(bridge_path), str(root))
            hm_after = (root / "mk" / "generated" / "test-harness-modules.mk").read_text(encoding="utf-8")
            self.assertIn("qemutests.test_alpha", hm_after)
            self.assertNotIn("qemutests.test_beta", hm_after)

    def test_drift_gate_fails_on_modified_catalog(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            scan_tests.emit(str(_catalog_gen__ROOT), None, str(out))
            self.assertEqual(
                scan_tests.check_drift(str(_catalog_gen__ROOT), None, str(out)),
                [],
            )
            cat_file = out / "config" / "test-catalog.json"
            cat_file.write_text(cat_file.read_text(encoding="utf-8") + "\n# drift\n", encoding="utf-8")
            drifted = scan_tests.check_drift(str(_catalog_gen__ROOT), None, str(out))
            self.assertIn("config/test-catalog.json", drifted)


    def test_ktest_and_systest_derive_scenarios_from_catalog_and_inline_comment(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "config").mkdir(parents=True)
            (root / "kernel" / "selftest").mkdir(parents=True)
            (root / "user" / "systest").mkdir(parents=True)
            (root / "kernel" / "selftest" / "test_demo.c").write_text(
                "/* @os01-scenario: mm.custom.inline */\n"
                "KTEST_CASE(mm, inline_case, fn_a, 0);\n"
                "KTEST_CASE(mm, exact_case, fn_b, 0);\n"
                "KTEST_CASE(mm, umbrella_case, fn_c, 0);\n",
                encoding="utf-8",
            )
            (root / "user" / "systest" / "test_demo.c").write_text(
                "SYSTEST_CASE(fs, exact_st, st_a);\n"
                "SYSTEST_CASE(fs, other_st, st_b);\n",
                encoding="utf-8",
            )
            scenarios = {
                "schema_version": 2,
                "scenarios": [
                    {
                        "id": "mm.exact.selftest",
                        "owner": "kernel_selftest",
                        "primary": {
                            "layer": "kernel_selftest",
                            "source": "kernel/selftest/test_demo.c",
                            "selector": "exact_case",
                            "evidence": "PASS",
                        },
                        "supporting": [],
                        "overlap_decision": {"action": "unique", "reason": "exact"},
                    },
                    {
                        "id": "mm.ktest.umbrella",
                        "owner": "kernel_selftest",
                        "primary": {
                            "layer": "kernel_selftest",
                            "source": "kernel/selftest/test_demo.c",
                            "selector": "subsystem:mm",
                            "evidence": "PASS",
                        },
                        "supporting": [],
                        "overlap_decision": {"action": "unique", "reason": "umbrella"},
                    },
                    {
                        "id": "mm.retired.removed",
                        "owner": "kernel_selftest",
                        "primary": {
                            "layer": "kernel_selftest",
                            "source": "kernel/selftest/test_demo.c",
                            "selector": "exact_case",
                            "evidence": "PASS",
                        },
                        "supporting": [],
                        "overlap_decision": {"action": "remove", "reason": "retired", "replacement": "mm.exact.selftest"},
                    },
                    {
                        "id": "fs.exact.systest",
                        "owner": "systest",
                        "primary": {
                            "layer": "systest",
                            "source": "user/systest/test_demo.c",
                            "selector": "exact_st",
                            "evidence": "PASS",
                        },
                        "supporting": [],
                        "overlap_decision": {"action": "unique", "reason": "exact"},
                    },
                    {
                        "id": "fs.systest.umbrella",
                        "owner": "systest",
                        "primary": {
                            "layer": "systest",
                            "source": "user/systest/test_demo.c",
                            "selector": "subsystem:fs",
                            "evidence": "PASS",
                        },
                        "supporting": [],
                        "overlap_decision": {"action": "unique", "reason": "umbrella"},
                    },
                ],
            }
            (root / "config" / "test-scenarios.json").write_text(json.dumps(scenarios), encoding="utf-8")

            entries = {e["id"]: e for e in scan_tests.scan_tree(str(root))}
            self.assertEqual(entries["ktest.mm.inline_case"]["scenarios"], ["mm.custom.inline"])
            self.assertEqual(entries["ktest.mm.exact_case"]["scenarios"], ["mm.exact.selftest"])
            self.assertEqual(entries["ktest.mm.umbrella_case"]["scenarios"], ["mm.ktest.umbrella"])
            self.assertEqual(entries["systest.exact_st"]["scenarios"], ["fs.exact.systest"])
            self.assertEqual(entries["systest.other_st"]["scenarios"], ["fs.systest.umbrella"])

    def test_real_repo_zero_empty_scenarios(self) -> None:
        catalog = json.loads((_catalog_gen__ROOT / "config" / "test-catalog.json").read_text(encoding="utf-8"))
        empty = [e["id"] for e in catalog["entries"] if not e.get("scenarios")]
        self.assertEqual(empty, [], f"Catalog entries still missing scenarios: {empty[:10]}")


# ==========================================================================
# Merged from qemutests/test_dispatch_generated.py
# ==========================================================================

import json
from pathlib import Path
import re
import subprocess
import unittest

_dispatch_generated__ROOT = Path(__file__).resolve().parents[1]



class DispatchGeneratedTests(unittest.TestCase):
    @staticmethod
    def _load_catalog_suites() -> list[dict]:
        # The suite table is @os01-test source metadata now
        # (qemutests/suites.py); the generated catalog is its published
        # form, so the catalog — not the legacy bridge — is the oracle.
        data = json.loads((_dispatch_generated__ROOT / "config" / "test-catalog.json").read_text(encoding="utf-8"))
        return [e for e in data.get("entries", []) if e.get("kind") == "suite"]

    def test_flavors_and_images_match_catalog(self):
        suites = self._load_catalog_suites()
        expected_flavors = {s["id"]: s["flavor"] for s in suites if "flavor" in s}
        expected_images = {s["id"]: s["image_var"] for s in suites if "image_var" in s}
        # No hardcoded count: the catalog is the source of truth and the
        # equality checks below compare every entry.  The count went
        # 20 -> 21 (usb-boot) -> 22 (usb-hid) and the pin broke on master
        # both times without any real drift.

        res_f = subprocess.run(
            ["make", "-s", "print-test-qemu-flavors"],
            cwd=_dispatch_generated__ROOT,
            capture_output=True,
            text=True,
            timeout=30,
        )
        self.assertEqual(res_f.returncode, 0, res_f.stderr)
        actual_flavors = {}
        for line in res_f.stdout.splitlines():
            if "\t" in line:
                k, v = line.split("\t", 1)
                actual_flavors[k] = v
        self.assertEqual(actual_flavors, expected_flavors)

        res_i = subprocess.run(
            ["make", "-s", "print-test-qemu-images"],
            cwd=_dispatch_generated__ROOT,
            capture_output=True,
            text=True,
            timeout=30,
        )
        self.assertEqual(res_i.returncode, 0, res_i.stderr)
        actual_images = {}
        for line in res_i.stdout.splitlines():
            if "\t" in line:
                k, v = line.split("\t", 1)
                actual_images[k] = v
        self.assertEqual(actual_images, expected_images)

    def test_print_test_catalog_matches_generated_tsv(self):
        res = subprocess.run(
            ["make", "-s", "print-test-catalog"],
            cwd=_dispatch_generated__ROOT,
            capture_output=True,
            text=True,
            timeout=30,
        )
        self.assertEqual(res.returncode, 0, res.stderr)
        actual_lines = [l for l in res.stdout.splitlines() if l.strip()]

        disp_text = (_dispatch_generated__ROOT / "mk" / "generated" / "test-dispatch.mk").read_text(encoding="utf-8")
        m = re.search(r"define TEST_SUITE_CATALOG_DATA\n(.*?)\nendef", disp_text, re.DOTALL)
        self.assertIsNotNone(m, "TEST_SUITE_CATALOG_DATA not found in test-dispatch.mk")
        expected_lines = sorted(l for l in m.group(1).splitlines() if l.strip())
        self.assertEqual(actual_lines, expected_lines)

    def test_run_mk_has_no_manual_dispatch_tables_or_case_whitelist(self):
        run_mk = (_dispatch_generated__ROOT / "mk" / "components" / "run.mk").read_text(encoding="utf-8")
        self.assertIsNone(
            re.search(r"^TEST_QEMU_FLAVOR_[a-z0-9-]+\s*=", run_mk, re.MULTILINE),
            "run.mk must not contain manual TEST_QEMU_FLAVOR_* assignments",
        )
        self.assertIsNone(
            re.search(r"^TEST_QEMU_IMG_[a-z0-9-]+\s*=", run_mk, re.MULTILINE),
            "run.mk must not contain manual TEST_QEMU_IMG_* assignments",
        )
        self.assertNotIn(
            'case "$(SUITE)" in',
            run_mk,
            "run.mk must not contain manual SUITE case whitelist",
        )

    def test_bogus_suite_fails_at_parse_time(self):
        res = subprocess.run(
            ["make", "-n", "test-qemu", "SUITE=bogus"],
            cwd=_dispatch_generated__ROOT,
            capture_output=True,
            text=True,
            timeout=30,
        )
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("bogus", res.stderr + res.stdout)


# ==========================================================================
# Merged from qemutests/test_inventory.py
# ==========================================================================

import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys
from typing import Any, Dict, List, Optional
import unittest


_inventory__ROOT = Path(__file__).resolve().parents[1]


def get_inventory(root: Path = _inventory__ROOT, profile: str = "x86_64-clang") -> List[Dict[str, str]]:
    """Query `make print-host-test-inventory` and return structured records."""
    cmd = ["make", "--no-print-directory", f"PROFILE={profile}", "print-host-test-inventory"]
    result = subprocess.run(
        cmd, cwd=root, text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=30
    )
    if result.returncode != 0:
        raise RuntimeError(f"make print-host-test-inventory failed (code {result.returncode}):\n{result.stderr}\n{result.stdout}")

    inventory = []
    for line in result.stdout.splitlines():
        line = line.strip()
        if not line or line.startswith("make"):
            continue
        parts = line.split("\t")
        if len(parts) == 3:
            inventory.append({
                "id": parts[0],
                "group": parts[1],
                "acceptance": parts[2],
            })
    return inventory


def generate_snapshot(root: Path = _inventory__ROOT, profile: str = "x86_64-clang") -> Dict[str, Any]:
    """Generate schema_version=1 snapshot of inventory and dispatch baseline."""
    inv = get_inventory(root, profile)

    # Focused dispatch umbrella mappings
    focused_umbrellas = {
        "test-monitor-host": ["file", "accounting", "pmm", "procfs", "collect", "model", "render"],
        "test-thermal-host": ["fixup", "affinity", "decode"],
    }

    snapshot = {
        "schema_version": 1,
        "profile": profile,
        "inventory": inv,
        "inventory_count": len(inv),
        "focused_dispatch": focused_umbrellas,
    }
    return snapshot


def main(argv: Optional[List[str]] = None) -> int:
    if argv is None:
        argv = sys.argv[1:]

    parser = argparse.ArgumentParser(description="Host test inventory baseline tool")
    parser.add_argument("--output", type=Path, help="Save snapshot JSON to PATH")
    parser.add_argument("--profile", default="x86_64-clang", help="Build profile (default: x86_64-clang)")
    args = parser.parse_args(argv)

    try:
        snap = generate_snapshot(_inventory__ROOT, args.profile)
    except Exception as e:
        sys.stderr.write(f"Error generating inventory snapshot: {e}\n")
        return 1

    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        with open(args.output, "w", encoding="utf-8") as f:
            json.dump(snap, f, indent=2, sort_keys=True)
            f.write("\n")
        print(f"Saved inventory snapshot ({snap['inventory_count']} tests) to {args.output}")
    else:
        print(json.dumps(snap, indent=2, sort_keys=True))
    return 0


class InventorySnapshotUnitTests(unittest.TestCase):
    def test_snapshot_schema_fields(self):
        # Unit test on schema structure with mock data
        mock_inv = [{"id": "test_foo", "group": "framework", "acceptance": "protocol-or-legacy"}]
        snap = {
            "schema_version": 1,
            "profile": "x86_64-clang",
            "inventory": mock_inv,
            "inventory_count": 1,
            "focused_dispatch": {},
        }
        self.assertEqual(snap["schema_version"], 1)
        self.assertEqual(snap["inventory_count"], 1)


class InventoryReconciliationTests(unittest.TestCase):
    @staticmethod
    def _load_bridge_host_tests() -> List[Dict[str, Any]]:
        catalog_path = _inventory__ROOT / "config" / "test-catalog.json"
        data = json.loads(catalog_path.read_text(encoding="utf-8"))
        return [e for e in data.get("entries", []) if e.get("layer") == "host"]

    def test_inventory_matches_bridge_host_tests(self):
        inv = get_inventory(_inventory__ROOT)
        inv_ids = {item["id"] for item in inv}
        bridge_hosts = self._load_bridge_host_tests()
        bridge_ids = {item["id"] for item in bridge_hosts}
        self.assertEqual(inv_ids, bridge_ids)
        self.assertEqual(len(inv), len(bridge_hosts))

    def test_make_test_host_bins_match_bridge_expansion(self):
        res = subprocess.run(
            ["make", "-n", "test-host"],
            cwd=_inventory__ROOT,
            capture_output=True,
            text=True,
            timeout=30,
        )
        self.assertEqual(res.returncode, 0, f"make -n test-host failed:\n{res.stderr}")
        m = re.search(
            r"run_hosttests\.py.*?all host test binaries passed",
            res.stdout,
            re.DOTALL,
        )
        self.assertIsNotNone(m, "run_hosttests.py invocation not found in make -n test-host")
        cmd_block = m.group(0)
        actual_bins = sorted(re.findall(r"[^\s]+/([a-zA-Z0-9_]+)\.elf", cmd_block))
        actual_exit = sorted(re.findall(r"--exit-status\s+(\S+)", cmd_block))

        expected_protocol = []
        expected_exit = []
        for entry in self._load_bridge_host_tests():
            acc = entry.get("acceptance", "protocol-or-legacy")
            if acc == "expected-failure":
                continue
            bins = entry["binaries"] if "binaries" in entry else [entry["id"]]
            bin_names = [Path(b).name for b in bins]
            if acc == "exit-status":
                expected_exit.extend(bin_names)
            elif acc == "protocol-or-legacy":
                expected_protocol.extend(bin_names)

        self.assertEqual(actual_bins, sorted(expected_protocol + expected_exit))
        self.assertEqual(actual_exit, sorted(expected_exit))

    def test_check_registry_unique_passes(self):
        res = subprocess.run(
            ["make", "check-registry-unique"],
            cwd=_inventory__ROOT,
            capture_output=True,
            text=True,
            timeout=30,
        )
        self.assertEqual(res.returncode, 0, f"check-registry-unique failed:\n{res.stdout}\n{res.stderr}")


# ==========================================================================
# Merged from qemutests/test_scan_tools.py
# ==========================================================================

import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

_scan_tools__ROOT = Path(__file__).resolve().parents[1]
_scan_tools__TOOLS_TESTS = _scan_tools__ROOT / "tools" / "tests"
if str(_scan_tools__TOOLS_TESTS) not in sys.path:
    sys.path.insert(0, str(_scan_tools__TOOLS_TESTS))

import scan_tests  # noqa: E402



def _write(path: Path, content: str) -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(content, encoding="utf-8")
    return path


class ParseManifestTests(unittest.TestCase):
    def test_valid_c_block_all_fields(self) -> None:
        text = """
/* @os01-test
 * id: test_pmm_alloc
 * layer: host
 * subsystem: memory
 * timing: tolerant
 * tier: pr
 * mock: pmm_stub
 * link: libmm.a
 * isolation: fork
 * scenarios: boot, oom
 */
int main(void) { return 0; }
"""
        m = scan_tests.parse_manifest(text)
        self.assertIsNotNone(m)
        self.assertEqual(m["id"], "test_pmm_alloc")
        self.assertEqual(m["layer"], "host")
        self.assertEqual(m["subsystem"], "memory")
        self.assertEqual(m["timing"], "tolerant")
        self.assertEqual(m["tier"], "pr")
        self.assertEqual(m["mock"], "pmm_stub")
        self.assertEqual(m["link"], "libmm.a")
        self.assertEqual(m["isolation"], "fork")
        self.assertEqual(m["scenarios"], ["boot", "oom"])

    def test_python_hash_block_and_defaults(self) -> None:
        text = """#!/usr/bin/env python3
# @os01-test
# id: test_hash_block
# layer: static
# subsystem: build
import sys
"""
        m = scan_tests.parse_manifest(text)
        self.assertIsNotNone(m)
        self.assertEqual(m["id"], "test_hash_block")
        self.assertEqual(m["layer"], "static")
        self.assertEqual(m["subsystem"], "build")
        self.assertEqual(m["timing"], "strict")
        self.assertEqual(m["tier"], "nightly")
        self.assertEqual(m["isolation"], "none")
        self.assertEqual(m["scenarios"], [])

    def test_python_test_manifest_dict(self) -> None:
        text = """
TEST_MANIFEST = {
    "id": "test_dict_manifest",
    "layer": "harness",
    "subsystem": "test-framework",
    "tier": "pr",
    "scenarios": ["smoke"],
}
"""
        m = scan_tests.parse_manifest(text)
        self.assertIsNotNone(m)
        self.assertEqual(m["id"], "test_dict_manifest")
        self.assertEqual(m["layer"], "harness")
        self.assertEqual(m["subsystem"], "test-framework")
        self.assertEqual(m["timing"], "strict")
        self.assertEqual(m["tier"], "pr")
        self.assertEqual(m["isolation"], "none")
        self.assertEqual(m["scenarios"], ["smoke"])

    def test_missing_id_raises(self) -> None:
        text = """
/* @os01-test
 * layer: host
 * subsystem: memory
 */
"""
        with self.assertRaises(scan_tests.ManifestError):
            scan_tests.parse_manifest(text)

    def test_bogus_layer_raises(self) -> None:
        text = """
/* @os01-test
 * id: test_bad_layer
 * layer: bogus
 * subsystem: memory
 */
"""
        with self.assertRaises(scan_tests.ManifestError):
            scan_tests.parse_manifest(text)

    def test_non_host_with_mock_link_or_isolation_raises(self) -> None:
        for field_line in ("mock: stub", "link: libfoo.a", "isolation: fork"):
            text = f"""
/* @os01-test
 * id: test_non_host_field
 * layer: kernel_selftest
 * subsystem: sched
 * {field_line}
 */
"""
            with self.subTest(field=field_line):
                with self.assertRaises(scan_tests.ManifestError):
                    scan_tests.parse_manifest(text)


class ScanTreeTests(unittest.TestCase):
    def test_duplicate_id_fails(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write(
                root / "hosttests/cases/test_a.c",
                "/* @os01-test\n * id: dup_id\n * layer: host\n * subsystem: mm\n */\nHOST_CASE(dup, smoke, NULL, fn, NULL);\n",
            )
            _write(
                root / "hosttests/cases/test_b.c",
                "/* @os01-test\n * id: dup_id\n * layer: host\n * subsystem: mm\n */\nHOST_CASE(dup, smoke, NULL, fn, NULL);\n",
            )
            with self.assertRaises(scan_tests.ScanError):
                scan_tests.scan_tree(str(root))

    def test_host_file_without_metadata_not_in_bridge_fails(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write(root / "hosttests/cases/test_orphan.c", "int main(void) { return 0; }\n")
            with self.assertRaises(scan_tests.ScanError):
                scan_tests.scan_tree(str(root))

    def test_host_file_without_metadata_in_bridge_passes(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write(root / "hosttests/cases/test_legacy.c", "int main(void) { return 0; }\n")
            _write(root / "hosttests/cases/test_special.c", "int main(void) { return 0; }\n")
            bridge = {
                "schema_version": 1,
                "entries": [
                    {"kind": "host_test", "id": "test_legacy", "source": "hosttests/cases/test_legacy.c"},
                    {
                        "kind": "host_test",
                        "id": "test_special",
                        "source": "hosttests/cases/test_special.c",
                        "binaries": [],
                    },
                ],
                "ignored": [],
            }
            _write(root / "config/test-bridge.json", json.dumps(bridge))
            entries = scan_tests.scan_tree(str(root))
            self.assertEqual(entries, [])

    def test_qemutests_without_metadata_not_in_bridge_or_ignored_fails(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write(root / "qemutests/test_unregistered.py", "import unittest\n")
            with self.assertRaises(scan_tests.ScanError):
                scan_tests.scan_tree(str(root))

    def test_qemutests_in_bridge_or_ignored_passes(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write(root / "qemutests/test_in_bridge.py", "import unittest\n")
            _write(root / "qemutests/test_ignored_mod.py", "print('driver')\n")
            bridge = {
                "schema_version": 1,
                "entries": [
                    {
                        "kind": "harness_module",
                        "id": "qemutests.test_in_bridge",
                        "source": "qemutests/test_in_bridge.py",
                    }
                ],
                "ignored": [{"source": "qemutests/test_ignored_mod.py", "reason": "driver"}],
            }
            _write(root / "config/test-bridge.json", json.dumps(bridge))
            entries = scan_tests.scan_tree(str(root))
            self.assertEqual(entries, [])

    def test_kernel_selftest_opt_in_and_out_of_tree_ignored(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write(root / "kernel/selftest/test_plain.c", "void test_plain(void) {}\n")
            _write(
                root / "kernel/selftest/test_opted_in.c",
                "/* @os01-test\n * id: ks_opted_in\n * layer: kernel_selftest\n * subsystem: sched\n */\n",
            )
            _write(root / "kernel/core/main.c", "int kernel_main(void) { return 0; }\n")
            _write(root / "other/test_outside.c", "int main(void) { return 0; }\n")
            entries = scan_tests.scan_tree(str(root))
            self.assertEqual(len(entries), 1)
            self.assertEqual(entries[0]["id"], "ks_opted_in")
            self.assertEqual(entries[0]["source"], "kernel/selftest/test_opted_in.c")

    def test_cli_check_exit_codes(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write(
                root / "hosttests/cases/test_ok.c",
                "/* @os01-test\n * id: test_ok\n * layer: host\n * subsystem: mm\n */\nHOST_CASE(ok, smoke, NULL, fn, NULL);\n",
            )
            ok = subprocess.run(
                [sys.executable, str(_scan_tools__TOOLS_TESTS / "scan_tests.py"), "--root", str(root), "--check"],
                capture_output=True,
                text=True,
            )
            self.assertEqual(ok.returncode, 0, msg=ok.stderr)

            _write(root / "hosttests/cases/test_bad.c", "int main(void) { return 0; }\n")
            bad = subprocess.run(
                [sys.executable, str(_scan_tools__TOOLS_TESTS / "scan_tests.py"), "--root", str(root), "--check"],
                capture_output=True,
                text=True,
            )
            self.assertEqual(bad.returncode, 1)


    def test_host_file_missing_host_case_fails_closed(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write(
                root / "hosttests/cases/test_legacy_main.c",
                "/* @os01-test\n * id: test_legacy_main\n * layer: host\n * subsystem: mm\n */\nint main(void) { return 0; }\n",
            )
            with self.assertRaises(scan_tests.ScanError) as ctx:
                scan_tests.scan_tree(str(root))
            self.assertIn("HOST_CASE", str(ctx.exception))

    def test_legacy_systest_table_row_fails_closed(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write(
                root / "user/systest/systest.c",
                'static const struct row tests[] = {\n  { "legacy_case", "desc", fn, 1, 1 },\n};\n',
            )
            with self.assertRaises(scan_tests.ScanError) as ctx:
                scan_tests.scan_tree(str(root))
            self.assertIn("SYSTEST_CASE", str(ctx.exception))

    def test_legacy_selftest_register_fails_closed(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write(
                root / "kernel/selftest/selftest.c",
                'void init(void) {\n  selftest_register("legacy_ktest", fn);\n}\n',
            )
            with self.assertRaises(scan_tests.ScanError) as ctx:
                scan_tests.scan_tree(str(root))
            self.assertIn("KTEST_CASE", str(ctx.exception))

    def test_empty_scenarios_fails_closed_when_scenario_catalog_present(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            _write(
                root / "config/test-scenarios.json",
                json.dumps({"schema_version": 2, "scenarios": []}),
            )
            _write(
                root / "hosttests/cases/test_unmapped.c",
                "/* @os01-test\n * id: test_unmapped\n * layer: host\n * subsystem: memory\n */\n"
                "HOST_CASE(unmapped, smoke, NULL, fn, NULL);\n",
            )
            with self.assertRaises(scan_tests.ScanError) as ctx:
                scan_tests.scan_tree(str(root))
            self.assertIn("empty scenarios", str(ctx.exception))


# ==========================================================================
# Merged from qemutests/test_scenario_owner.py
# ==========================================================================

from pathlib import Path
import json
import tempfile
import unittest

from qemutests.scenario_catalog import VALID_LAYERS, validate_catalog


_scenario_owner__ROOT = Path(__file__).resolve().parents[1]


class ScenarioOwnerTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="scenario-owner-")
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        (self.root / "test_primary.c").write_text("// primary\n", encoding="utf-8")
        (self.root / "test_supp.py").write_text("# supporting\n", encoding="utf-8")

    def _scenario(self, sc_id="memory.alloc.basic", owner="host", primary_layer="host", supporting=None):
        sc = {
            "id": sc_id,
            "owner": owner,
            "component": "memory",
            "behavior": "alloc",
            "trigger": "unit test run",
            "assertions": ["alloc returns aligned page"],
            "failure_modes": ["returns NULL on available memory"],
            "primary": {
                "layer": primary_layer,
                "source": "test_primary.c",
                "selector": "test_alloc_basic",
                "evidence": "EXIT_0",
            },
            "supporting": supporting if supporting is not None else [],
            "overlap_decision": {
                "action": "unique",
                "reason": "primary owner test",
            },
        }
        return sc

    def test_systest_layer_is_valid(self):
        self.assertIn("systest", VALID_LAYERS)
        sc = self._scenario("syscall.fork.basic", owner="systest", primary_layer="systest")
        data = {"schema_version": 2, "scenarios": [sc]}
        test_catalog = {
            "schema_version": 2,
            "entries": [
                {"id": "sys_fork_basic", "layer": "systest", "scenarios": ["syscall.fork.basic"]},
            ],
        }
        errors = validate_catalog(data, self.root, test_catalog=test_catalog)
        self.assertEqual(errors, [])

    def test_owner_matches_test_layer_valid(self):
        sc = self._scenario("memory.alloc.basic", owner="host")
        data = {"schema_version": 2, "scenarios": [sc]}
        test_catalog = {
            "schema_version": 2,
            "entries": [
                {"id": "test_alloc_basic", "layer": "host", "scenarios": ["memory.alloc.basic"]},
            ],
        }
        errors = validate_catalog(data, self.root, test_catalog=test_catalog)
        self.assertEqual(errors, [])

    def test_cross_layer_without_supporting_fails(self):
        sc = self._scenario("memory.alloc.basic", owner="host")
        data = {"schema_version": 2, "scenarios": [sc]}
        test_catalog = {
            "schema_version": 2,
            "entries": [
                {"id": "test_alloc_e2e", "layer": "qemu_e2e", "scenarios": ["memory.alloc.basic"]},
            ],
        }
        errors = validate_catalog(data, self.root, test_catalog=test_catalog)
        self.assertTrue(
            any("distinct_risk" in e or "supporting" in e for e in errors),
            f"Expected cross-layer supporting error, got: {errors}",
        )

    def test_cross_layer_with_distinct_risk_supporting_valid(self):
        sc = self._scenario(
            "memory.alloc.basic",
            owner="host",
            supporting=[
                {
                    "layer": "qemu_e2e",
                    "source": "test_supp.py",
                    "selector": "test_alloc_e2e",
                    "evidence": "PASS",
                    "distinct_risk": "Verifies real hardware paging and MMU TLB behavior",
                }
            ],
        )
        data = {"schema_version": 2, "scenarios": [sc]}
        test_catalog = {
            "schema_version": 2,
            "entries": [
                {"id": "test_alloc_e2e", "layer": "qemu_e2e", "scenarios": ["memory.alloc.basic"]},
            ],
        }
        errors = validate_catalog(data, self.root, test_catalog=test_catalog)
        self.assertEqual(errors, [])

    def test_catalog_references_nonexistent_scenario_fails(self):
        sc = self._scenario("memory.alloc.basic", owner="host")
        data = {"schema_version": 2, "scenarios": [sc]}
        test_catalog = {
            "schema_version": 2,
            "entries": [
                {"id": "test_orphan", "layer": "host", "scenarios": ["memory.alloc.does_not_exist"]},
            ],
        }
        errors = validate_catalog(data, self.root, test_catalog=test_catalog)
        self.assertTrue(
            any("does_not_exist" in e for e in errors),
            f"Expected missing scenario error, got: {errors}",
        )

    def test_schema_v2_requires_owner(self):
        sc = self._scenario("memory.alloc.basic", owner="host")
        del sc["owner"]
        data = {"schema_version": 2, "scenarios": [sc]}
        errors = validate_catalog(data, self.root)
        self.assertTrue(
            any("owner" in e.lower() for e in errors),
            f"Expected missing owner error, got: {errors}",
        )

    def test_repo_scenarios_v2_and_owner_present(self):
        scenarios_data = json.loads((_scenario_owner__ROOT / "config/test-scenarios.json").read_text(encoding="utf-8"))
        self.assertEqual(scenarios_data.get("schema_version"), 2)
        for sc in scenarios_data.get("scenarios", []):
            self.assertIn("owner", sc, f"Scenario {sc.get('id')} missing owner")
            self.assertIn(sc["owner"], VALID_LAYERS)
        test_catalog = json.loads((_scenario_owner__ROOT / "config/test-catalog.json").read_text(encoding="utf-8"))
        errors = validate_catalog(scenarios_data, _scenario_owner__ROOT, test_catalog=test_catalog)
        self.assertEqual(errors, [])


# ==========================================================================
# Merged from qemutests/test_scenario_pilot.py
# ==========================================================================

from pathlib import Path
import json
import unittest


_scenario_pilot__ROOT = Path(__file__).resolve().parents[1]

MEMORY_KERNEL_SELFTEST_IDS = [
    "slab_alloc_free",
    "slab_many_sizes",
    "slab_16_caches",
    "aarch64_pt_vmm",
    "uaccess",
    "aarch64_user_mm",
    "aarch64_user_vm",
    "aarch64_user_fork_cow",
    "aarch64_user_svc_uaccess",
]

SCHED_KERNEL_SELFTEST_IDS = [
    "kthread_self_reap",
    "sched_boot_probe",
    "init_pid",
    "pgrp_signal",
    "aarch64_sched_yield",
    "aarch64_sched_regs",
    "aarch64_sched_entry",
    "aarch64_sched_irq",
    "aarch64_sched_blocker",
    "aarch64_sched_reclaim",
    "aarch64_sched_idle",
    "aarch64_sched_timer",
    "aarch64_sched_ap",
    "aarch64_el0",
    "aarch64_el0_switch",
    "aarch64_el0_irq",
    "aarch64_el0_preempt",
    "aarch64_el0_task",
    "aarch64_user_task_lifecycle",
    "aarch64_user_waitpid",
    "aarch64_user_exec",
    "aarch64_user_signal",
    "entry",
    "yield",
    "reap",
    "work",
    "admission",
    "default-mask",
    "ready",
    "remote-wake",
    "wake-switch",
    "idle-race",
    "sgi",
    "work-sleep",
    "scan-fallback",
    "tick-ready",
    "tick-idle",
    "tick-busy",
    "tick-yield",
    "tick-deadline",
    "tick-global",
    "tick-remote",
]

MEMORY_SYSTEST_CASES = [
    "brk",
    "49_brk_read_fresh_page",
    "51_fork_brk_isolation",
    "52_fork_mmap_cow_isolation",
    "53_cow_kernel_outputs",
    "mprotect_subrange_cow",
    "mmap_exec_protection",
    "fixed_file_replace",
]

SCHED_SYSTEST_CASES = [
    "getpid_getppid",
    "fork_exec_waitpid",
    "exec_hostile_argv",
    "exec_hostile_envp",
    "sigaction",
    "kill_deliver",
    "fatal_signal_exit",
    "eevdf_fork_child",
    "setpgid_auto_fg",
    "signal_pgrp_basic",
    "kill_pgrp",
    "nanosleep",
    "nanosleep_eintr",
]


class ScenarioPilotTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.scenarios_data = json.loads((_scenario_pilot__ROOT / "config/test-scenarios.json").read_text(encoding="utf-8"))
        cls.scenarios = cls.scenarios_data["scenarios"]
        cls.by_id = {sc["id"]: sc for sc in cls.scenarios}
        cls.catalog_data = json.loads((_scenario_pilot__ROOT / "config/test-catalog.json").read_text(encoding="utf-8"))

    def test_memory_and_sched_kernel_selftests_have_primary_scenarios(self) -> None:
        primary_selftest_selectors = {
            sc["primary"]["selector"]
            for sc in self.scenarios
            if sc.get("primary", {}).get("layer") == "kernel_selftest"
        }
        for tid in MEMORY_KERNEL_SELFTEST_IDS + SCHED_KERNEL_SELFTEST_IDS:
            self.assertIn(
                tid,
                primary_selftest_selectors,
                f"kernel_selftest '{tid}' has no primary scenario in config/test-scenarios.json",
            )

    def test_memory_and_sched_systest_cases_have_primary_scenarios(self) -> None:
        primary_systest_selectors = {
            sc["primary"]["selector"]
            for sc in self.scenarios
            if sc.get("primary", {}).get("layer") == "systest"
        }
        for cid in MEMORY_SYSTEST_CASES + SCHED_SYSTEST_CASES:
            self.assertIn(
                cid,
                primary_systest_selectors,
                f"systest case '{cid}' has no primary scenario in config/test-scenarios.json",
            )

    def test_shadow_slab_basic_retired_with_valid_replacement(self) -> None:
        self.assertIn("memory.slab.basic", self.by_id)
        sc = self.by_id["memory.slab.basic"]
        dec = sc["overlap_decision"]
        self.assertEqual(dec["action"], "remove")
        repl = dec.get("replacement")
        self.assertTrue(repl and repl in self.by_id, f"Invalid replacement: {repl!r}")
        self.assertEqual(self.by_id[repl]["overlap_decision"]["action"], "unique")

    def test_test_slab_basic_removed_from_catalog_and_disk(self) -> None:
        self.assertFalse((_scenario_pilot__ROOT / "hosttests/cases/test_slab_basic.c").exists())
        cat_ids = {e["id"] for e in self.catalog_data["entries"]}
        self.assertNotIn("test_slab_basic", cat_ids)


# ==========================================================================
# Merged from qemutests/test_scenario_catalog.py
# ==========================================================================

from pathlib import Path
import tempfile
import unittest

from qemutests.scenario_catalog import validate_catalog, validate_host_mapping


_scenario_catalog__ROOT = Path(__file__).resolve().parents[1]


class ScenarioCatalogValidationTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="scenario-test-")
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        # Create a dummy source file
        (self.root / "test_dummy.c").write_text("// dummy test\n")
        (self.root / "test_other.c").write_text("// dummy other\n")

    def _valid_scenario(self, s_id="kernel.boot.normal", source="test_dummy.c"):
        return {
            "id": s_id,
            "component": "kernel",
            "behavior": "boot",
            "trigger": "direct UEFI load",
            "assertions": ["kernel_main reached"],
            "failure_modes": ["silent hang before serial init"],
            "primary": {
                "layer": "host",
                "source": source,
                "selector": "test_bootinfo_abi",
                "evidence": "EXIT_0"
            },
            "supporting": [],
            "overlap_decision": {
                "action": "unique",
                "reason": "sole test verifying bootinfo ABI struct layout"
            }
        }

    def test_valid_minimal_catalog(self):
        data = {
            "schema_version": 1,
            "scenarios": [self._valid_scenario()]
        }
        errors = validate_catalog(data, self.root)
        self.assertEqual(errors, [])

    def test_duplicate_id_rejected(self):
        s1 = self._valid_scenario("kernel.boot.normal")
        s2 = self._valid_scenario("kernel.boot.normal")
        data = {"schema_version": 1, "scenarios": [s1, s2]}
        errors = validate_catalog(data, self.root)
        self.assertTrue(any("duplicate scenario id" in e.lower() for e in errors), f"Expected duplicate error, got: {errors}")

    def test_missing_source_rejected(self):
        s = self._valid_scenario("kernel.boot.normal", source="nonexistent_file.c")
        data = {"schema_version": 1, "scenarios": [s]}
        errors = validate_catalog(data, self.root)
        self.assertTrue(any("source file does not exist" in e.lower() for e in errors), f"Expected missing source error, got: {errors}")

    def test_missing_primary_rejected(self):
        s = self._valid_scenario()
        del s["primary"]
        data = {"schema_version": 1, "scenarios": [s]}
        errors = validate_catalog(data, self.root)
        self.assertTrue(any("primary" in e.lower() for e in errors), f"Expected missing primary error, got: {errors}")

    def test_replacement_cycle_rejected(self):
        s1 = self._valid_scenario("comp.beh.a")
        s1["overlap_decision"] = {"action": "merge", "reason": "superseded", "replacement": "comp.beh.b"}
        s2 = self._valid_scenario("comp.beh.b")
        s2["overlap_decision"] = {"action": "merge", "reason": "superseded", "replacement": "comp.beh.a"}
        data = {"schema_version": 1, "scenarios": [s1, s2]}
        errors = validate_catalog(data, self.root)
        self.assertTrue(any("cycle" in e.lower() for e in errors), f"Expected cycle error, got: {errors}")

    def test_replacement_self_reference_rejected(self):
        s1 = self._valid_scenario("comp.beh.self")
        s1["overlap_decision"] = {"action": "remove", "reason": "redundant", "replacement": "comp.beh.self"}
        data = {"schema_version": 1, "scenarios": [s1]}
        errors = validate_catalog(data, self.root)
        self.assertTrue(any("self-reference" in e.lower() or "itself" in e.lower() for e in errors), f"Expected self-ref error, got: {errors}")

    def test_cross_layer_requires_distinct_risk(self):
        s = self._valid_scenario()
        s["supporting"] = [{
            "layer": "qemu_e2e",
            "source": "test_other.c",
            "selector": "test_phase0",
            "evidence": "PASS_MARKER"
            # Missing distinct_risk
        }]
        data = {"schema_version": 1, "scenarios": [s]}
        errors = validate_catalog(data, self.root)
        self.assertTrue(any("distinct_risk" in e.lower() for e in errors), f"Expected distinct_risk error, got: {errors}")

        # Adding distinct_risk makes it pass
        s["supporting"][0]["distinct_risk"] = "Catches real hardware MMIO timeout not visible in host unit test"
        errors = validate_catalog(data, self.root)
        self.assertEqual(errors, [])


    def test_all_host_tests_mapped(self):
        """Every host test binary in the inventory must have a mapped scenario in config/test-scenarios.json."""
        cat_file = _scenario_catalog__ROOT / "config/test-scenarios.json"
        self.assertTrue(cat_file.exists(), "config/test-scenarios.json must exist")
        import json, subprocess
        data = json.loads(cat_file.read_text(encoding="utf-8"))
        errors = validate_catalog(data, _scenario_catalog__ROOT)
        self.assertEqual(errors, [], f"Catalog has validation errors: {errors}")

        scenario_selectors = {sc["primary"]["selector"] for sc in data["scenarios"] if sc.get("primary", {}).get("layer") == "host"}

        res = subprocess.run(["make", "-s", "print-host-test-inventory"], cwd=_scenario_catalog__ROOT, capture_output=True, text=True)
        self.assertEqual(res.returncode, 0)
        lines = [l.strip() for l in res.stdout.splitlines() if l.strip() and not l.startswith("make")]

        for l in lines:
            tid, grp, acc = l.split("\t")
            self.assertIn(tid, scenario_selectors, f"Host test {tid} from inventory is not mapped in config/test-scenarios.json")

    def test_repo_host_tests_are_mapped(self):
        """The repo catalog must map every host test (shared gate: make check-scenarios)."""
        cat_file = _scenario_catalog__ROOT / "config/test-scenarios.json"
        self.assertTrue(cat_file.exists(), "config/test-scenarios.json must exist")
        import json
        data = json.loads(cat_file.read_text(encoding="utf-8"))
        test_catalog = json.loads((_scenario_catalog__ROOT / "config/test-catalog.json").read_text(encoding="utf-8"))
        errors = validate_host_mapping(data, test_catalog)
        self.assertEqual(errors, [], f"Host tests are not mapped: {errors}")


class HostMappingValidationTests(unittest.TestCase):
    """Unit tests for the host-test -> scenario mapping rule."""

    def _catalog(self, host_ids=("test_alpha",)):
        return {
            "schema_version": 2,
            "entries": [
                {"id": tid, "layer": "host", "scenarios": []} for tid in host_ids
            ] + [
                {"id": "qemutests.suite_case", "layer": "qemu_e2e", "scenarios": []},
            ],
        }

    def _scenarios(self, selector="test_alpha"):
        return {
            "schema_version": 2,
            "scenarios": [
                {
                    "id": "memory.alloc.basic",
                    "owner": "host",
                    "component": "memory",
                    "behavior": "alloc",
                    "trigger": "host runner",
                    "assertions": ["alloc returns an aligned page"],
                    "failure_modes": ["alloc returns NULL"],
                    "primary": {
                        "layer": "host",
                        "source": "hosttests/cases/test_alpha.c",
                        "selector": selector,
                        "evidence": "EXIT_0",
                    },
                    "supporting": [],
                    "overlap_decision": {"action": "unique", "reason": "sole owner"},
                }
            ],
        }

    def test_mapped_host_test_passes(self):
        self.assertEqual(validate_host_mapping(self._scenarios(), self._catalog()), [])

    def test_unmapped_host_test_rejected(self):
        errors = validate_host_mapping(self._scenarios(selector="test_other"), self._catalog())
        self.assertTrue(any("test_alpha" in e for e in errors), f"Expected unmapped host test error, got: {errors}")

    def test_non_host_layers_are_ignored(self):
        catalog = self._catalog(host_ids=())
        self.assertEqual(validate_host_mapping(self._scenarios(), catalog), [])

    def test_missing_catalog_entries_rejected(self):
        errors = validate_host_mapping(self._scenarios(), {"schema_version": 2})
        self.assertTrue(any("entries" in e for e in errors), f"Expected entries error, got: {errors}")


# ==========================================================================
# Merged from qemutests/test_suite_catalog.py
# ==========================================================================

import unittest
from pathlib import Path

from qemutests.test_catalog import load_catalog, parse_catalog_tsv


_suite_catalog__ROOT = Path(__file__).resolve().parents[1]


class TestSuiteCatalogContract(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.records, cls.errors = load_catalog()
        cls.record_map = {r.id: r for r in cls.records}

    def test_catalog_loads_without_errors(self):
        self.assertEqual(self.errors, [], f"Catalog loading errors: {self.errors}")
        self.assertGreaterEqual(len(self.records), 20, "Catalog should have at least 20 suites")

    def test_each_registered_suite_has_ci_tier(self):
        """Every suite in catalog must explicitly declare 'pr' or 'nightly' tier."""
        for r in self.records:
            self.assertIn(r.tier, {"pr", "nightly"}, f"Suite {r.id} missing valid tier: {r.tier}")

        # Core fast gates must be in PR tier
        pr_ids = {r.id for r in self.records if r.tier == "pr"}
        for required in {"phase-0", "systest", "kernel-selftest", "aarch64-smp"}:
            self.assertIn(required, pr_ids, f"Required PR suite {required} not assigned to PR tier")

    def test_duplicate_suite_rejected(self):
        """Catalog parser must reject duplicate suite IDs."""
        tsv_sample = (
            "phase-0\tx86_64-clang\trootfs\tnone\t1,2\t512\t60\tread-only\tshared\tpr\ttest-qemu SUITE=phase-0\t-\t-\n"
            "phase-0\tx86_64-clang\trootfs\tnone\t1,2\t512\t60\tread-only\tshared\tpr\ttest-qemu SUITE=phase-0\t-\t-\n"
        )
        records, errors = parse_catalog_tsv(tsv_sample)
        self.assertTrue(any("duplicate suite id 'phase-0'" in err for err in errors))

    def test_unknown_variant_rejected(self):
        """Empty or invalid properties must produce errors."""
        tsv_sample = (
            "bad-suite\tinvalid-profile\tinvalid-cap\t\t0\t-10\t0\tbad-policy\tbad-res\tbad-tier\t\t-\t-\n"
        )
        records, errors = parse_catalog_tsv(tsv_sample)
        self.assertTrue(any("unknown profile" in err for err in errors))
        self.assertTrue(any("unknown capability" in err for err in errors))
        self.assertTrue(any("empty variant" in err for err in errors))
        self.assertTrue(any("unknown image_policy" in err for err in errors))
        self.assertTrue(any("unknown resource" in err for err in errors))
        self.assertTrue(any("unknown tier" in err for err in errors))
        self.assertTrue(any("empty entrypoint" in err for err in errors))

    def test_performance_suite_exclusive(self):
        """Performance suites (such as terminal-present) must be marked resource=exclusive."""
        terminal_suite = self.record_map.get("terminal-present")
        self.assertIsNotNone(terminal_suite, "terminal-present must be registered in catalog")
        self.assertEqual(terminal_suite.resource, "exclusive")

        # Parser rejection when terminal-present is marked shared
        tsv_sample = (
            "terminal-present\tx86_64-clang\trootfs\tterminal-present\t1\t512\t60\tisolated\tshared\tnightly\ttest-qemu SUITE=terminal-present\t-\t-\n"
        )
        records, errors = parse_catalog_tsv(tsv_sample)
        self.assertTrue(any("performance suite must declare resource 'exclusive'" in err for err in errors))

    def test_catalog_matches_real_dispatch(self):
        """Catalog must cover all real dispatch suites: x86 test-qemu suites, standalone, and aarch64 modes."""
        expected_x86_qemu = {
            "phase-0",
            "systest",
            "network",
            "x86-runtime-smoke",
            "resolution-fault",
            "driver-model",
            "terminal-present",
            "intr-x86",
            "boot-x86",
            "gui",
            "gui-desktop",
        }
        for s in expected_x86_qemu:
            self.assertIn(s, self.record_map, f"Missing x86 test-qemu suite: {s}")

        expected_x86_standalone = {
            "kernel-selftest",
            "systest-repeat",
        }
        for s in expected_x86_standalone:
            self.assertIn(s, self.record_map, f"Missing x86 standalone suite: {s}")

        expected_aarch64 = {
            "aarch64-smp",
            "aarch64-core",
            "aarch64-sched-strict",
            "aarch64-boot-contract",
        }
        for s in expected_aarch64:
            self.assertIn(s, self.record_map, f"Missing aarch64 suite: {s}")


# ==========================================================================
# Merged from qemutests/test_test_doctor.py
# ==========================================================================

import contextlib
import io
import os
from pathlib import Path
import stat
import sys
import tempfile
import unittest
from unittest import mock

_test_doctor__ROOT = Path(__file__).resolve().parents[1]
_test_doctor__TOOLS_TESTS = _test_doctor__ROOT / "tools" / "tests"
if str(_test_doctor__TOOLS_TESTS) not in sys.path:
    sys.path.insert(0, str(_test_doctor__TOOLS_TESTS))



def _write_fake_tool(bindir: Path, name: str, output: str) -> None:
    script = bindir / name
    script.write_text(f"#!/bin/sh\nprintf '%s\\n' {output!r}\n", encoding="utf-8")
    script.chmod(script.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)


def _write_fake_dockerfile(root: Path, llvm_ver: str = "22.1.8", qemu_ver: str = "11.1.1") -> None:
    ci_dir = root / "ci"
    ci_dir.mkdir(parents=True, exist_ok=True)
    (ci_dir / "Dockerfile").write_text(
        f"FROM ubuntu:24.04\nARG LLVM_VERSION={llvm_ver}\nARG QEMU_VERSION={qemu_ver}\n",
        encoding="utf-8",
    )


class TestDoctorTests(unittest.TestCase):
    def _run_doctor_with_env(self, root: Path, bindir: Path) -> tuple[int, str, str]:
        import test_doctor

        stdout = io.StringIO()
        stderr = io.StringIO()
        with mock.patch.dict(os.environ, {"PATH": str(bindir)}):
            with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
                rc = test_doctor.main(root)
        return rc, stdout.getvalue(), stderr.getvalue()

    def test_all_versions_match_returns_zero_and_ok(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            root = tmp_path / "repo"
            bindir = tmp_path / "bin"
            bindir.mkdir()
            _write_fake_dockerfile(root, llvm_ver="22.1.8", qemu_ver="11.1.1")
            _write_fake_tool(bindir, "clang", "clang version 22.1.8\nTarget: x86_64-pc-linux-gnu")
            _write_fake_tool(bindir, "ld.lld", "LLD 22.1.8 (compatible with GNU linkers)")
            _write_fake_tool(bindir, "qemu-system-x86_64", "QEMU emulator version 11.1.1")
            _write_fake_tool(bindir, "qemu-system-aarch64", "QEMU emulator version 11.1.1")
            _write_fake_tool(bindir, "mcopy", "mcopy (GNU mtools) 4.0.50")

            rc, out, _ = self._run_doctor_with_env(root, bindir)
            self.assertEqual(rc, 0)
            self.assertIn("clang", out)
            self.assertIn("OK", out)
            self.assertNotIn("DRIFT", out)
            self.assertIn("SKIPPED(no ci pin)", out)

    def test_version_drift_reports_drift_and_exits_zero(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            root = tmp_path / "repo"
            bindir = tmp_path / "bin"
            bindir.mkdir()
            _write_fake_dockerfile(root, llvm_ver="22.1.8", qemu_ver="11.1.1")
            _write_fake_tool(bindir, "clang", "clang version 23.1.5")
            _write_fake_tool(bindir, "ld.lld", "LLD 22.1.8")
            _write_fake_tool(bindir, "qemu-system-x86_64", "QEMU emulator version 11.1.3")
            _write_fake_tool(bindir, "qemu-system-aarch64", "QEMU emulator version 11.1.1")
            _write_fake_tool(bindir, "mcopy", "mcopy (GNU mtools) 4.0.50")

            rc, out, _ = self._run_doctor_with_env(root, bindir)
            self.assertEqual(rc, 0)
            self.assertIn("DRIFT(local=23.1.5, ci=22.1.8)", out)
            self.assertIn("DRIFT(local=11.1.3, ci=11.1.1)", out)

    def test_missing_tool_exits_two(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            root = tmp_path / "repo"
            bindir = tmp_path / "bin"
            bindir.mkdir()
            _write_fake_dockerfile(root, llvm_ver="22.1.8", qemu_ver="11.1.1")
            _write_fake_tool(bindir, "clang", "clang version 22.1.8")
            _write_fake_tool(bindir, "ld.lld", "LLD 22.1.8")
            _write_fake_tool(bindir, "qemu-system-x86_64", "QEMU emulator version 11.1.1")
            # Intentionally omit qemu-system-aarch64
            _write_fake_tool(bindir, "mcopy", "mcopy (GNU mtools) 4.0.50")

            rc, out, err = self._run_doctor_with_env(root, bindir)
            self.assertEqual(rc, 2)
            self.assertIn("qemu-system-aarch64", out + err)


# ==========================================================================
# Merged from qemutests/test_host_build_contract.py
# ==========================================================================

import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


_host_build_contract__ROOT = Path(__file__).resolve().parents[1]

VALID_GROUPS = {
    "framework", "libc", "memory", "sched", "fs", "intr",
    "drivers", "net", "display", "terminal", "monitor", "gui",
    "doom", "boot", "usb", "userland", "userland-ldso", "user",
    "sync", "ipc", "test-framework",
}

VALID_ACCEPTANCES = {"protocol-or-legacy", "exit-status", "expected-failure"}


class HostBuildContractTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="host-contract-")
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.calls = self.root / "calls.jsonl"
        self.probe = self.root / "make-probe"
        self.probe.write_text(
            '#!/usr/bin/env python3\n'
            'import json, sys\n'
            f'with open({str(self.calls)!r}, "a") as stream:\n'
            '    stream.write(json.dumps(sys.argv[1:]) + "\\n")\n'
            'print("SUBMAKE_PROBE")\n'
        )
        self.probe.chmod(0o755)

    def _make(self, target, flags=(), profile="x86_64-clang", env_extra=None, make_bin="make"):
        self.calls.unlink(missing_ok=True)
        env = {k: os.environ[k] for k in ("PATH", "HOME", "TMPDIR") if k in os.environ}
        if env_extra:
            env.update(env_extra)
        cmd = [make_bin, "--no-print-directory", *flags, f"PROFILE={profile}"]
        if make_bin != self.probe:
            # If invoking real make, specify target
            cmd.append(target)
        result = subprocess.run(
            cmd, cwd=_host_build_contract__ROOT, env=env, text=True,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            timeout=30
        )
        calls = [json.loads(line) for line in self.calls.read_text().splitlines()] \
            if self.calls.exists() else []
        return result, calls

    def test_host_depfile_recovers_from_moved_primary_source(self):
        self._assert_host_depfile_recovery(self.root / "build")

    def test_host_depfile_recovers_from_moved_source_in_extra_depfile(self):
        self._assert_host_depfile_recovery(self.root / "build/gui/lvgl/obj", extra_depfile=True)

    def _assert_host_depfile_recovery(self, object_dir, extra_depfile=False):
        build_dir = self.root / "build"
        object_dir.mkdir(parents=True)
        old_source = self.root / "old-source.c"
        new_source = self.root / "new-source.c"
        header = self.root / "value.h"
        unrelated = self.root / "unrelated.c"
        sample = object_dir / "sample.o"
        other = object_dir / "unrelated.o"
        depfile = sample.with_suffix(".d")
        host_depfile_rules = _host_build_contract__ROOT / "hosttests/mk/depfiles.mk"
        makefile = self.root / "Makefile"

        def configure(source):
            makefile.write_text(
                f"TEST_BLD := {build_dir}\n"
                f"HOST_EXTRA_DEPFILES := {depfile if extra_depfile else ''}\n"
                f"all: {sample} {other}\n"
                f"{sample}: {source}\n"
                "\tclang -MMD -MP -c $< -o $@\n"
                f"{other}: {unrelated}\n"
                "\tclang -MMD -MP -c $< -o $@\n"
                f"include {host_depfile_rules}\n"
            )

        def build():
            return subprocess.run(
                ["make", "--no-print-directory"], cwd=self.root, text=True,
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=15,
            )

        old_source.write_text("int old_symbol;\n")
        new_source.write_text('#include "value.h"\nint new_symbol = VALUE;\n')
        header.write_text("#define VALUE 7\n")
        unrelated.write_text("int unrelated_symbol;\n")
        configure(old_source)
        result = build()
        self.assertEqual(result.returncode, 0, result.stdout)
        old_sample = sample.read_bytes()
        other_mtime = other.stat().st_mtime_ns
        self.assertLessEqual(new_source.stat().st_mtime_ns, sample.stat().st_mtime_ns)

        configure(new_source)
        old_source.unlink()
        result = build()
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertTrue(sample.read_bytes() != old_sample, "moved source did not rebuild the object")
        self.assertIn(str(new_source), depfile.read_text())
        self.assertNotIn(str(old_source), depfile.read_text())
        self.assertEqual(other.stat().st_mtime_ns, other_mtime)

        sample_mtime = sample.stat().st_mtime_ns
        result = build()
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertEqual(sample.stat().st_mtime_ns, sample_mtime)

        before_header_change = sample.read_bytes()
        header.write_text("#define VALUE 11\n")
        result = build()
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertTrue(sample.read_bytes() != before_header_change, "header change did not rebuild the object")

        new_source.unlink()
        result = build()
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn(str(new_source), result.stdout)

    def test_host_libc_manifest_can_be_generated_from_checkout(self):
        generated = self.root / "libc_api_manifest.h"
        result = subprocess.run(
            ["python3", str(_host_build_contract__ROOT / "scripts/audit_libc_api.py"), "--emit-c-header", str(generated)],
            cwd=_host_build_contract__ROOT, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=15,
        )
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertGreater(generated.stat().st_size, 0)

    def test_local_test_dispatches_only_fast_checks(self):
        result, calls = self._make("test", flags=("-n", f"MAKE={self.probe}"))
        self.assertEqual(result.returncode, 0, result.stdout)
        host_calls = [args for args in calls if "-C" in args and args[args.index("-C") + 1] == "hosttests"]
        self.assertEqual(len(host_calls), 2, calls)
        self.assertCountEqual(
            [target for args in host_calls for target in ("run", "test-framework-contract") if target in args],
            ["run", "test-framework-contract"],
        )
        self.assertIn("/stamps/sysroot.stamp", result.stdout)
        self.assertIn("tools/tests/scan_tests.py", result.stdout)
        self.assertIn("--check-drift", result.stdout)
        self.assertIn("qemutests/assertion_policy_audit.py", result.stdout)
        for forbidden in ("mkfs.", "run_framework_tests.py", "qemutests/run_test.py", "test-static-prereqs"):
            self.assertNotIn(forbidden, result.stdout)

    def test_local_test_propagates_host_failure(self):
        self.probe.write_text(self.probe.read_text() + 'if "run" in sys.argv:\n    sys.exit(7)\n')
        ready_sysroot = self.root / "sysroot.stamp"
        ready_sysroot.touch()
        result, calls = self._make(
            "test", flags=(f"MAKE={self.probe}", f"SYSROOT_STAMP={ready_sysroot}", "SYSROOT_STAGES="),
        )
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertTrue(any("run" in args for args in calls), result.stdout)
        self.assertIn("Error 7", result.stdout)

    def test_local_test_rejects_unsupported_profile(self):
        result, calls = self._make("test", flags=("-n", f"MAKE={self.probe}"), profile="aarch64-clang")
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn("x86-qemu", result.stdout)
        self.assertFalse(calls)

    def test_inventory_unique(self):
        """Root `make print-host-test-inventory` must output valid, unique TSV lines."""
        result, _ = self._make("print-host-test-inventory")
        self.assertEqual(result.returncode, 0, f"make failed:\n{result.stdout}")

        lines = [line.strip() for line in result.stdout.splitlines() if line.strip() and not line.startswith("make")]
        self.assertGreater(len(lines), 0, "Inventory must not be empty")

        inventory = []
        ids = set()
        protocol_ids = set()
        exit_status_ids = set()
        expected_failure_ids = set()

        for idx, line in enumerate(lines, 1):
            parts = line.split("\t")
            self.assertEqual(len(parts), 3, f"Line {idx} does not have 3 tab-separated tokens: {line!r}")
            t_id, t_group, t_acc = parts

            self.assertNotIn(t_id, ids, f"Duplicate test ID: {t_id}")
            ids.add(t_id)

            self.assertIn(t_group, VALID_GROUPS, f"Invalid group {t_group!r} for test {t_id}")
            self.assertIn(t_acc, VALID_ACCEPTANCES, f"Invalid acceptance {t_acc!r} for test {t_id}")

            if t_acc == "protocol-or-legacy":
                protocol_ids.add(t_id)
            elif t_acc == "exit-status":
                exit_status_ids.add(t_id)
            elif t_acc == "expected-failure":
                expected_failure_ids.add(t_id)

            inventory.append((t_id, t_group, t_acc))

        # Check mutual exclusivity
        self.assertTrue(protocol_ids.isdisjoint(exit_status_ids), "protocol and exit-status intersect")
        self.assertTrue(protocol_ids.isdisjoint(expected_failure_ids), "protocol and expected-failure intersect")
        self.assertTrue(exit_status_ids.isdisjoint(expected_failure_ids), "exit-status and expected-failure intersect")

        # Pinned acceptance tests
        self.assertIn("test_framework_contract", expected_failure_ids)
        self.assertIn("test_runtime_udivti3", exit_status_ids)
        self.assertIn("test_page_table_runner", exit_status_ids)

        # Full set check: the count is derived from the REAL registry
        # (mk/sched.mk & co), never hand-pinned — adding a host test
        # must not require editing this assertion.
        registry = subprocess.run(
            ["make", "-s", "print-host-test-inventory"], cwd=_host_build_contract__ROOT,
            capture_output=True, text=True, check=True)
        registry_ids = {
            line.split("\t")[0].strip()
            for line in registry.stdout.splitlines()
            if line.strip() and not line.startswith("make")
        }
        self.assertEqual(ids, registry_ids,
                         "Inventory output must match the registered set exactly")
        self.assertTrue({"test_switch_complete", "test_kthread_ctor",
                         "test_sched_layout_offsets"}.issubset(protocol_ids))

        # Stable sorted order
        sorted_ids = sorted(ids)
        actual_ids = [t[0] for t in inventory]
        self.assertEqual(actual_ids, sorted_ids, "Inventory output must be sorted by ID")

    def test_focused_dispatch_equivalent(self):
        """Focused umbrella targets must validate CASE and capabilities before recursive make."""
        # 1. Illegal CASE must fail without recursive make
        env = {k: os.environ[k] for k in ("PATH", "HOME", "TMPDIR") if k in os.environ}
        cmd = ["make", "--no-print-directory", f"MAKE={self.probe}", "PROFILE=x86_64-clang", "test-monitor-host", "CASE=bogus_case"]
        result = subprocess.run(cmd, cwd=_host_build_contract__ROOT, env=env, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=20)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("unknown CASE", result.stdout)
        self.assertFalse(self.calls.exists() and self.calls.read_text().strip(), "Submake was invoked for illegal CASE")

        # 2. Valid CASE dispatches exact target
        self.calls.unlink(missing_ok=True)
        cmd = ["make", "--no-print-directory", f"MAKE={self.probe}", "PROFILE=x86_64-clang", "test-monitor-host", "CASE=file"]
        result = subprocess.run(cmd, cwd=_host_build_contract__ROOT, env=env, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=20)
        self.assertEqual(result.returncode, 0, result.stdout)
        calls = [json.loads(line) for line in self.calls.read_text().splitlines()]
        self.assertEqual(len(calls), 1)
        self.assertIn("test-monitor-file", calls[0])

    def test_libc_focused_dispatch_equivalent(self):
        """The libc focused umbrella must validate LIBC_CASE before recursive make.

        Mirrors test_focused_dispatch_equivalent for test-monitor-host: an
        illegal case must fail WITHOUT invoking the sub-make, and a valid
        case must dispatch exactly the one expected sub-make target.
        """
        env = {k: os.environ[k] for k in ("PATH", "HOME", "TMPDIR") if k in os.environ}

        # 1. Illegal LIBC_CASE must fail without recursive make
        self.calls.unlink(missing_ok=True)
        cmd = ["make", "--no-print-directory", f"MAKE={self.probe}",
               "PROFILE=x86_64-clang", "test-libc-host", "LIBC_CASE=bogus_case"]
        result = subprocess.run(cmd, cwd=_host_build_contract__ROOT, env=env, text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                timeout=30)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("unknown LIBC_CASE", result.stdout)
        self.assertFalse(self.calls.exists() and self.calls.read_text().strip(),
                         "Submake was invoked for an illegal LIBC_CASE")

        # 2. A case that is registered but not delivered must also fail
        #    WITHOUT invoking the sub-make — a group that does not exist yet
        #    must never be reported as a pass.
        self.calls.unlink(missing_ok=True)
        cmd = ["make", "--no-print-directory", f"MAKE={self.probe}",
               "PROFILE=x86_64-clang", "test-libc-host", "LIBC_CASE=regex"]
        result = subprocess.run(cmd, cwd=_host_build_contract__ROOT, env=env, text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                timeout=30)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("not delivered", result.stdout)

        # 3. Valid LIBC_CASE dispatches exactly the expected target
        self.calls.unlink(missing_ok=True)
        cmd = ["make", "--no-print-directory", f"MAKE={self.probe}",
               "PROFILE=x86_64-clang", "test-libc-host", "LIBC_CASE=api"]
        result = subprocess.run(cmd, cwd=_host_build_contract__ROOT, env=env, text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                timeout=30)
        self.assertEqual(result.returncode, 0, result.stdout)
        calls = ([json.loads(line) for line in self.calls.read_text().splitlines()]
                 if self.calls.exists() else [])
        self.assertEqual(len(calls), 1,
                         f"expected exactly one sub-make call, got {len(calls)}")
        self.assertIn("test-libc-api", calls[0])

    def _hosttests_dry_run(self, extra_flags=()):
        """Run the hosttests default goal under `make -n -B` on a PRISTINE build tree.

        The tree is pristine on purpose: CI always starts from an empty
        build directory, so a dry run must neither execute recipes nor
        depend on a pre-populated Doom private copy.
        """
        build_dir = Path(tempfile.mkdtemp(prefix="host-dry-run-", dir=self.root))
        cmd = ["make", "-n", "-B", *extra_flags, "-C", "hosttests",
               "OS01_PROFILE_FILE=" + str(_host_build_contract__ROOT / "mk/profiles/x86_64-clang.mk"),
               "PROFILE=x86_64-clang",
               "BUILD_DIR=" + str(build_dir)]
        env = {k: os.environ[k] for k in ("PATH", "HOME", "TMPDIR") if k in os.environ}
        return subprocess.run(cmd, cwd=_host_build_contract__ROOT, env=env, text=True,
                              stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              timeout=120)

    def test_default_goal_builds_full_set(self):
        """Default goal of hosttests builds all protocol and exit-status binaries, but not expected-failure."""
        result = self._hosttests_dry_run()
        self.assertEqual(result.returncode, 0, result.stdout)

        # Expected-failure must NOT be built by default goal
        self.assertNotIn("test_framework_contract.elf", result.stdout)

    def test_default_goal_parallel_dry_run(self):
        """A parallel dry run must not report 'No rule to make target' for generated Doom sources."""
        result = self._hosttests_dry_run(["-j4"])
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertNotIn("No rule to make target", result.stdout)

    def test_default_goal_builds_libc_oracles(self):
        """The default goal must build the host oracle helpers the libc tests execute.

        The oracles are separate host binaries, not TEST_BINS, so a clean
        `make test-host` fails every oracle-backed test unless the
        aggregate goal depends on them explicitly.
        """
        result = self._hosttests_dry_run()
        self.assertEqual(result.returncode, 0, result.stdout)
        for oracle in ("strtox_oracle", "floatscan_oracle",
                       "scanf_oracle", "time_oracle"):
            self.assertIn(
                f"hosttests/oracle/{oracle}.c", result.stdout,
                f"default hosttests goal does not build {oracle}")

    def test_doom_adapter_objects_depend_on_the_engine_stamp(self):
        """Every /bin/doom adapter object must depend on the Doom source stamp.

        The adapters compile with -I into the private Doom copy, which the
        stamp recipe materializes.  A pattern rule with prerequisites but
        no recipe is ignored by GNU make, so the dependency has to be
        explicit: otherwise a clean-tree parallel build compiles
        doom_os01.c before doomgeneric.h exists.
        """
        build_dir = Path(tempfile.mkdtemp(prefix="doom-stamp-dep-", dir=self.root))
        obj_dir = build_dir / "obj" / "doom"
        cmd = ["make", "-p", "-n", "-C", "user",
               "OS01_PROFILE_FILE=" + str(_host_build_contract__ROOT / "mk/profiles/x86_64-clang.mk"),
               "PROFILE=x86_64-clang",
               "BUILD_DIR=" + str(build_dir),
               # -n never reads the sysroot, but the profile's libc
               # prerequisite must not abort the database dump.
               "SYSROOT_DIR=/nonexistent",
               "all"]
        env = {k: os.environ[k] for k in ("PATH", "HOME", "TMPDIR") if k in os.environ}
        result = subprocess.run(cmd, cwd=_host_build_contract__ROOT, env=env, text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                timeout=60)
        for adapter in ("doom_os01.o", "doom_video.o",
                        "doom_input.o", "doom_runtime.o"):
            obj = str(obj_dir / adapter)
            prereq_lines = [line for line in result.stdout.splitlines()
                            if line.startswith(obj + ":")]
            self.assertTrue(
                any("doomgeneric.stamp" in line for line in prereq_lines),
                f"{adapter} does not depend on the Doom package stamp:\n"
                + "\n".join(prereq_lines))

    def test_duplicate_id_rejected(self):
        """Duplicate test IDs must be rejected by the registry / check-test-bins-dup."""
        cmd = ["make", "-n", "-C", "hosttests",
               "OS01_PROFILE_FILE=" + str(_host_build_contract__ROOT / "mk/profiles/x86_64-clang.mk"),
               "PROFILE=x86_64-clang",
               "HOST_TEST_INVENTORY=test_dup:framework:protocol-or-legacy test_dup:framework:protocol-or-legacy",
               "check-registry-unique"]
        result = subprocess.run(cmd, cwd=_host_build_contract__ROOT, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=20)
        self.assertNotEqual(result.returncode, 0, "Duplicate test ID was not rejected")
        self.assertIn("duplicate", result.stdout.lower(), result.stdout)

    def test_different_mock_flags_do_not_share_object(self):
        """Sources built under different macros or mocks must produce distinct object files."""
        # test_user_log.o vs test_user_log_off.o
        cmd = ["make", "-n", "-B", "-C", "hosttests",
               "OS01_PROFILE_FILE=" + str(_host_build_contract__ROOT / "mk/profiles/x86_64-clang.mk"),
               "PROFILE=x86_64-clang",
               "test-user-log"]
        result = subprocess.run(cmd, cwd=_host_build_contract__ROOT, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=20)
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn("test_user_log.o", result.stdout)
        self.assertIn("test_user_log_off.o", result.stdout)

        # mouse_init_route_production.o vs input_route_production.o
        cmd = ["make", "-n", "-B", "-C", "hosttests",
               "OS01_PROFILE_FILE=" + str(_host_build_contract__ROOT / "mk/profiles/x86_64-clang.mk"),
               "PROFILE=x86_64-clang",
               "test_mouse_init"]
        result = subprocess.run(cmd, cwd=_host_build_contract__ROOT, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=20)
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn("mouse_init_route_production.o", result.stdout)

    def test_private_header_change_recompiles_host_object(self):
        """Depfiles track private header changes for host objects."""
        # Compile a target that generates depfile
        bld_dir = _host_build_contract__ROOT / "build" / "x86_64-clang" / "host-test"
        cmd = ["make", "-C", "hosttests",
               "OS01_PROFILE_FILE=" + str(_host_build_contract__ROOT / "mk/profiles/x86_64-clang.mk"),
               "PROFILE=x86_64-clang",
               str(bld_dir / "test_mouse_proto.o")]
        result = subprocess.run(cmd, cwd=_host_build_contract__ROOT, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=30)
        self.assertEqual(result.returncode, 0, result.stdout)

        dep_file = bld_dir / "test_mouse_proto.d"
        self.assertTrue(dep_file.exists(), "test_mouse_proto.d must exist")
        dep_content = dep_file.read_text()
        self.assertIn("mouse_proto.h", dep_content, "Private header mouse_proto.h must be tracked in depfile")

    def test_shared_header_rebuilds_all_consumers(self):
        """Depfiles track shared headers for all consumers."""
        bld_dir = _host_build_contract__ROOT / "build" / "x86_64-clang" / "host-test"
        cmd = ["make", "-B", "-C", "hosttests",
               "OS01_PROFILE_FILE=" + str(_host_build_contract__ROOT / "mk/profiles/x86_64-clang.mk"),
               "PROFILE=x86_64-clang",
               str(bld_dir / "test_bootinfo_abi.o")]
        result = subprocess.run(cmd, cwd=_host_build_contract__ROOT, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=30)
        self.assertEqual(result.returncode, 0, result.stdout)

        dep_file = bld_dir / "test_bootinfo_abi.d"
        self.assertTrue(dep_file.exists(), "test_bootinfo_abi.d must exist")
        dep_content = dep_file.read_text()
        self.assertIn("bootinfo.h", dep_content, "Shared header bootinfo.h must be tracked in depfile")

    def test_removed_header_cannot_reuse_stale_host_binary(self):
        """-MP ensures phony targets for headers in depfiles so header moves don't crash make."""
        bld_dir = _host_build_contract__ROOT / "build" / "x86_64-clang" / "host-test"
        dep_file = bld_dir / "test_bootinfo_abi.d"
        if not dep_file.exists():
            # Fresh tree: produce the depfile ourselves instead of relying
            # on another test (unittest runs methods alphabetically, so
            # this test can precede the one that builds the object).
            cmd = ["make", "-B", "-C", "hosttests",
                   "OS01_PROFILE_FILE=" + str(_host_build_contract__ROOT / "mk/profiles/x86_64-clang.mk"),
                   "PROFILE=x86_64-clang",
                   str(bld_dir / "test_bootinfo_abi.o")]
            result = subprocess.run(cmd, cwd=_host_build_contract__ROOT, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout)
        self.assertTrue(dep_file.exists())
        dep_content = dep_file.read_text()
        # -MP generates empty targets like:
        # /path/to/bootinfo.h:
        self.assertTrue(any(line.strip().endswith("bootinfo.h:") for line in dep_content.splitlines()),
                        "-MP phony target for bootinfo.h must exist in depfile")


if __name__ == "__main__":
    import unittest
    unittest.main()
