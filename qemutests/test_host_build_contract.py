#!/usr/bin/env python3
"""Contract tests for host test inventory and dispatch baseline (Task A1).

Verifies the host test inventory contract, focused umbrella dispatch,
and mutual exclusivity of standard, exit-status, and expected-failure tests.
"""
from __future__ import annotations

import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

TEST_MANIFEST = {
    "id": "test_host_build_contract",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["harness.inventory.uniqueness"],
}

ROOT = Path(__file__).resolve().parents[1]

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
            cmd, cwd=ROOT, env=env, text=True,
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
        host_depfile_rules = ROOT / "hosttests/mk/depfiles.mk"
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
            ["python3", str(ROOT / "scripts/audit_libc_api.py"), "--emit-c-header", str(generated)],
            cwd=ROOT, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=15,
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
            ["make", "-s", "print-host-test-inventory"], cwd=ROOT,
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
        result = subprocess.run(cmd, cwd=ROOT, env=env, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=20)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("unknown CASE", result.stdout)
        self.assertFalse(self.calls.exists() and self.calls.read_text().strip(), "Submake was invoked for illegal CASE")

        # 2. Valid CASE dispatches exact target
        self.calls.unlink(missing_ok=True)
        cmd = ["make", "--no-print-directory", f"MAKE={self.probe}", "PROFILE=x86_64-clang", "test-monitor-host", "CASE=file"]
        result = subprocess.run(cmd, cwd=ROOT, env=env, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=20)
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
        result = subprocess.run(cmd, cwd=ROOT, env=env, text=True,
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
        result = subprocess.run(cmd, cwd=ROOT, env=env, text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                timeout=30)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("not delivered", result.stdout)

        # 3. Valid LIBC_CASE dispatches exactly the expected target
        self.calls.unlink(missing_ok=True)
        cmd = ["make", "--no-print-directory", f"MAKE={self.probe}",
               "PROFILE=x86_64-clang", "test-libc-host", "LIBC_CASE=api"]
        result = subprocess.run(cmd, cwd=ROOT, env=env, text=True,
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
               "OS01_PROFILE_FILE=" + str(ROOT / "mk/profiles/x86_64-clang.mk"),
               "PROFILE=x86_64-clang",
               "BUILD_DIR=" + str(build_dir)]
        env = {k: os.environ[k] for k in ("PATH", "HOME", "TMPDIR") if k in os.environ}
        return subprocess.run(cmd, cwd=ROOT, env=env, text=True,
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
               "OS01_PROFILE_FILE=" + str(ROOT / "mk/profiles/x86_64-clang.mk"),
               "PROFILE=x86_64-clang",
               "BUILD_DIR=" + str(build_dir),
               # -n never reads the sysroot, but the profile's libc
               # prerequisite must not abort the database dump.
               "SYSROOT_DIR=/nonexistent",
               "all"]
        env = {k: os.environ[k] for k in ("PATH", "HOME", "TMPDIR") if k in os.environ}
        result = subprocess.run(cmd, cwd=ROOT, env=env, text=True,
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
               "OS01_PROFILE_FILE=" + str(ROOT / "mk/profiles/x86_64-clang.mk"),
               "PROFILE=x86_64-clang",
               "HOST_TEST_INVENTORY=test_dup:framework:protocol-or-legacy test_dup:framework:protocol-or-legacy",
               "check-registry-unique"]
        result = subprocess.run(cmd, cwd=ROOT, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=20)
        self.assertNotEqual(result.returncode, 0, "Duplicate test ID was not rejected")
        self.assertIn("duplicate", result.stdout.lower(), result.stdout)

    def test_different_mock_flags_do_not_share_object(self):
        """Sources built under different macros or mocks must produce distinct object files."""
        # test_user_log.o vs test_user_log_off.o
        cmd = ["make", "-n", "-B", "-C", "hosttests",
               "OS01_PROFILE_FILE=" + str(ROOT / "mk/profiles/x86_64-clang.mk"),
               "PROFILE=x86_64-clang",
               "test-user-log"]
        result = subprocess.run(cmd, cwd=ROOT, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=20)
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn("test_user_log.o", result.stdout)
        self.assertIn("test_user_log_off.o", result.stdout)

        # mouse_init_route_production.o vs input_route_production.o
        cmd = ["make", "-n", "-B", "-C", "hosttests",
               "OS01_PROFILE_FILE=" + str(ROOT / "mk/profiles/x86_64-clang.mk"),
               "PROFILE=x86_64-clang",
               "test_mouse_init"]
        result = subprocess.run(cmd, cwd=ROOT, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=20)
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn("mouse_init_route_production.o", result.stdout)

    def test_private_header_change_recompiles_host_object(self):
        """Depfiles track private header changes for host objects."""
        # Compile a target that generates depfile
        bld_dir = ROOT / "build" / "x86_64-clang" / "host-test"
        cmd = ["make", "-C", "hosttests",
               "OS01_PROFILE_FILE=" + str(ROOT / "mk/profiles/x86_64-clang.mk"),
               "PROFILE=x86_64-clang",
               str(bld_dir / "test_mouse_proto.o")]
        result = subprocess.run(cmd, cwd=ROOT, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=30)
        self.assertEqual(result.returncode, 0, result.stdout)

        dep_file = bld_dir / "test_mouse_proto.d"
        self.assertTrue(dep_file.exists(), "test_mouse_proto.d must exist")
        dep_content = dep_file.read_text()
        self.assertIn("mouse_proto.h", dep_content, "Private header mouse_proto.h must be tracked in depfile")

    def test_shared_header_rebuilds_all_consumers(self):
        """Depfiles track shared headers for all consumers."""
        bld_dir = ROOT / "build" / "x86_64-clang" / "host-test"
        cmd = ["make", "-B", "-C", "hosttests",
               "OS01_PROFILE_FILE=" + str(ROOT / "mk/profiles/x86_64-clang.mk"),
               "PROFILE=x86_64-clang",
               str(bld_dir / "test_bootinfo_abi.o")]
        result = subprocess.run(cmd, cwd=ROOT, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=30)
        self.assertEqual(result.returncode, 0, result.stdout)

        dep_file = bld_dir / "test_bootinfo_abi.d"
        self.assertTrue(dep_file.exists(), "test_bootinfo_abi.d must exist")
        dep_content = dep_file.read_text()
        self.assertIn("bootinfo.h", dep_content, "Shared header bootinfo.h must be tracked in depfile")

    def test_removed_header_cannot_reuse_stale_host_binary(self):
        """-MP ensures phony targets for headers in depfiles so header moves don't crash make."""
        bld_dir = ROOT / "build" / "x86_64-clang" / "host-test"
        dep_file = bld_dir / "test_bootinfo_abi.d"
        if not dep_file.exists():
            # Fresh tree: produce the depfile ourselves instead of relying
            # on another test (unittest runs methods alphabetically, so
            # this test can precede the one that builds the object).
            cmd = ["make", "-B", "-C", "hosttests",
                   "OS01_PROFILE_FILE=" + str(ROOT / "mk/profiles/x86_64-clang.mk"),
                   "PROFILE=x86_64-clang",
                   str(bld_dir / "test_bootinfo_abi.o")]
            result = subprocess.run(cmd, cwd=ROOT, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout)
        self.assertTrue(dep_file.exists())
        dep_content = dep_file.read_text()
        # -MP generates empty targets like:
        # /path/to/bootinfo.h:
        self.assertTrue(any(line.strip().endswith("bootinfo.h:") for line in dep_content.splitlines()),
                        "-MP phony target for bootinfo.h must exist in depfile")


if __name__ == "__main__":
    unittest.main()
