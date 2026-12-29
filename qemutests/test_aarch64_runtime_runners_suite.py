"""Consolidated AArch64 user runtime, SError, network boot/e2e, and systest runner tests."""

from __future__ import annotations

TEST_MANIFEST = {
    "id": "qemutests.test_aarch64_runtime_runners_suite",
    "layer": "harness",
    "subsystem": "test-framework",
    "scenarios": [
        "test_framework.aarch64_runners.unit"
    ],
    "tier": "pr"
}


# ==========================================================================
# Merged from qemutests/test_aarch64_user_runtime.py
# ==========================================================================

import shutil
import subprocess
import sys
import unittest
from pathlib import Path


_aarch64_user_runtime___ROOT = Path(__file__).resolve().parents[1]
if str(_aarch64_user_runtime___ROOT) not in sys.path:
    sys.path.insert(0, str(_aarch64_user_runtime___ROOT))

from qemutests import aarch64_user_runtime as _aarch64_user_runtime__runner  # noqa: E402


def _good_irq_trace():
    return (
        "[TEST] START v=1 suite=kernel-selftest expected=1\n"
        "[TEST] SELECT aarch64_user_runtime_irq required=1\n"
        "[TEST] BEGIN aarch64_user_runtime_irq\n"
        "[TEST] PASS aarch64_user_runtime_irq\n"
        "[TEST] END suite=kernel-selftest total=1 passed=1 failed=0 skipped=0\n"
        "[INFO] [user-runtime] irq-samples eoi_a=3 eoi_b=4 "
        "switch_resume_a=2 switch_resume_b=2\n"
        "[INFO] [user-runtime] PASS case=irq cpu_mask=1\n"
        "[selftest] done (failed=0)\n"
    )


def _good_asid_trace():
    return (
        "[TEST] START v=1 suite=kernel-selftest expected=1\n"
        "[TEST] SELECT aarch64_user_runtime_asid required=1\n"
        "[TEST] BEGIN aarch64_user_runtime_asid\n"
        "[TEST] PASS aarch64_user_runtime_asid\n"
        "[TEST] END suite=kernel-selftest total=1 passed=1 failed=0 skipped=0\n"
        "[INFO] [user-runtime] asid-samples asid_a=1 asid_b=2 "
        "clean_switches=4 full_flushes=0 reused=1\n"
        "[INFO] [user-runtime] PASS case=asid cpu_mask=1\n"
        "[selftest] done (failed=0)\n"
    )


def _good_smp_trace():
    return (
        "[TEST] START v=1 suite=kernel-selftest expected=1\n"
        "[TEST] SELECT aarch64_user_runtime_smp required=1\n"
        "[TEST] BEGIN aarch64_user_runtime_smp\n"
        "[TEST] PASS aarch64_user_runtime_smp\n"
        "[TEST] END suite=kernel-selftest total=1 passed=1 failed=0 skipped=0\n"
        "[INFO] [user-runtime] explicit_pin pid=10 cpu=0 mask=1\n"
        "[INFO] [user-runtime] explicit_pin pid=11 cpu=1 mask=2\n"
        "[INFO] [user-runtime] smp-samples child_cpu=1 "
        "cpu0_eoi=3 cpu1_eoi=3 cpu0_sw=2 cpu1_sw=2 "
        "cow_last_free=1 waitpid_blocked=1 waitpid_exit=42 "
        "leaked_roots=0 leaked_pages=0\n"
        "[INFO] [user-runtime] PASS case=smp cpu_mask=3\n"
        "[selftest] done (failed=0)\n"
    )


def _good_migration_trace():
    lines = [
        "[TEST] START v=1 suite=kernel-selftest expected=1",
        "[TEST] SELECT aarch64_user_runtime_migration required=1",
        "[TEST] BEGIN aarch64_user_runtime_migration",
        "[TEST] PASS aarch64_user_runtime_migration",
        "[TEST] END suite=kernel-selftest total=1 passed=1 failed=0 skipped=0",
    ]
    seq = 1

    def ev(kind, **kw):
        nonlocal seq
        fields = " ".join(f"{k}={v}" for k, v in kw.items())
        lines.append(
            f"[INFO] [user-runtime] migration-event seq={seq} kind={kind} {fields}"
        )
        seq += 1

    ev("baseline", roots=0, pages=100, asids=0)
    ev("spawn", pid=20, cpu=1, mask=3)
    ev("fork", pid=21, cpu=0, mask=3)
    ev("fork", pid=22, cpu=1, mask=3)
    ev("cow_check", pid=21, va="0x40001000", cow_val="0x2222")
    ev("old_load", pid=21, cpu=0, root="0x50010000", asid=2,
       va="0x40000000", pa="0x50001000", data="0x1111")

    # Move 1: 0 -> 1 (idle AP 8-tick window)
    ev("irq_save", move_id=1, pid=21, cpu=0, root="0x50010000", asid=2, frame="0xffff00001000")
    ev("hw_detach", move_id=1, pid=21, cpu=0, root="0x50010000", asid=2)
    ev("root_unpublish", move_id=1, pid=21, cpu=0, root="0x50010000", asid=2)
    ev("tail", move_id=1, pid=21, cpu=0, root="0x50010000", asid=2, on_cpu=0)
    ev("idle_zero", cpu=1, rq_nr=0, pending=0, cadence=0)
    ev("wfi_enter", cpu=1)
    for i in range(1, 8):
        ev("idle_tick", cpu=1, intid=30, idx=i)
        ev("idle_check", cpu=1, idx=i, wfi=1, sgi=0, other_irq=0, ap_work=0, direct_sched=0)
    ev("idle_tick", cpu=1, intid=30, idx=8)
    ev("idle_take", cpu=1, sgi=0, other_irq=0, ap_work=0, direct_sched=0)
    ev("commit", move_id=1, pid=21, cpu=1, root="0x50010000", asid=2, src=0, dst=1)
    ev("pick", move_id=1, pid=21, cpu=1, root="0x50010000", asid=2, on_cpu=1)
    ev("hw_install", move_id=1, pid=21, cpu=1, root="0x50010000", asid=2)
    ev("irq_resume", move_id=1, pid=21, cpu=1, root="0x50010000", asid=2, frame="0xffff00001000", match=1)
    ev("el0_after", move_id=1, pid=21, cpu=1, root="0x50010000", asid=2, x13="0xcafe0001", tpidr="0xbeef1234")

    # Remap on CPU 1: munmap, mmap, demand fault, mprotect
    ev("edit_begin", pid=21, cpu=1, root="0x50010000", asid=2, tx=1, op="munmap")
    ev("tlbi_done", pid=21, cpu=1, root="0x50010000", asid=2, tx=1, op="munmap")
    ev("edit_leaf", pid=21, cpu=1, root="0x50010000", asid=2, tx=1, op="munmap", old_pte="0x50001743", new_pte="0x0")
    ev("edit_begin", pid=21, cpu=1, root="0x50010000", asid=2, tx=2, op="mmap")
    ev("tlbi_done", pid=21, cpu=1, root="0x50010000", asid=2, tx=2, op="mmap")
    ev("edit_vma", pid=21, cpu=1, root="0x50010000", asid=2, tx=2, op="mmap", leaf_absent=1)
    ev("edit_begin", pid=21, cpu=1, root="0x50010000", asid=2, tx=3, op="fault")
    ev("tlbi_done", pid=21, cpu=1, root="0x50010000", asid=2, tx=3, op="fault")
    ev("edit_leaf", pid=21, cpu=1, root="0x50010000", asid=2, tx=3, op="fault", old_pte="0x0", new_pte="0x50020743")
    ev("edit_begin", pid=21, cpu=1, root="0x50010000", asid=2, tx=4, op="mprotect")
    ev("tlbi_done", pid=21, cpu=1, root="0x50010000", asid=2, tx=4, op="mprotect")
    ev("edit_leaf", pid=21, cpu=1, root="0x50010000", asid=2, tx=4, op="mprotect", old_pte="0x50020743", new_pte="0x500207c3")
    ev("remap", pid=21, cpu=1, root="0x50010000", asid=2, va="0x40000000", pa="0x50020000", data="0x3333")

    # Move 2: 1 -> 0 (BSP tick schedule)
    ev("irq_save", move_id=2, pid=21, cpu=1, root="0x50010000", asid=2, frame="0xffff00001000")
    ev("hw_detach", move_id=2, pid=21, cpu=1, root="0x50010000", asid=2)
    ev("root_unpublish", move_id=2, pid=21, cpu=1, root="0x50010000", asid=2)
    ev("tail", move_id=2, pid=21, cpu=1, root="0x50010000", asid=2, on_cpu=0)
    ev("bsp_tick_schedule", move_id=2, cpu=0, bsp_req=1, sgi=0, ap_work=0, direct_sched=0)
    ev("commit", move_id=2, pid=21, cpu=0, root="0x50010000", asid=2, src=1, dst=0)
    ev("pick", move_id=2, pid=21, cpu=0, root="0x50010000", asid=2, on_cpu=1)
    ev("hw_install", move_id=2, pid=21, cpu=0, root="0x50010000", asid=2)
    ev("irq_resume", move_id=2, pid=21, cpu=0, root="0x50010000", asid=2, frame="0xffff00001000", match=1)
    ev("el0_after", move_id=2, pid=21, cpu=0, root="0x50010000", asid=2, x13="0xcafe0002", tpidr="0xbeef1234")

    ev("new_load", pid=21, cpu=0, root="0x50010000", asid=2, va="0x40000000", pa="0x50020000", data="0x3333")
    ev("permission_abort", pid=21, cpu=0, root="0x50010000", asid=2, va="0x40000000", pa="0x50020000", data="0x3333", ec="0x24", fsc="0xf", far="0x40000000", wnr=1)
    ev("wait_status", child_pid=21, returned_pid=21, status=-14)
    ev("parent_check", pid=20, va="0x40000000", pa="0x50001000",
       data="0x1111", cow_val="0x1111")

    # Move 3: child 22 1 -> 0, copy_ok/copy_denied, exec
    ev("irq_save", move_id=3, pid=22, cpu=1, root="0x50030000", asid=3, frame="0xffff00002000")
    ev("hw_detach", move_id=3, pid=22, cpu=1, root="0x50030000", asid=3)
    ev("root_unpublish", move_id=3, pid=22, cpu=1, root="0x50030000", asid=3)
    ev("tail", move_id=3, pid=22, cpu=1, root="0x50030000", asid=3, on_cpu=0)
    ev("bsp_tick_schedule", move_id=3, cpu=0, bsp_req=1, sgi=0, ap_work=0, direct_sched=0)
    ev("commit", move_id=3, pid=22, cpu=0, root="0x50030000", asid=3, src=1, dst=0)
    ev("pick", move_id=3, pid=22, cpu=0, root="0x50030000", asid=3, on_cpu=1)
    ev("hw_install", move_id=3, pid=22, cpu=0, root="0x50030000", asid=3)
    ev("irq_resume", move_id=3, pid=22, cpu=0, root="0x50030000", asid=3, frame="0xffff00002000", match=1)
    ev("el0_after", move_id=3, pid=22, cpu=0, root="0x50030000", asid=3, x13="0xcafe0003", tpidr="0xbeef5678")

    ev("copy_ok", pid=22, cpu=0, ret=16)
    ev("copy_denied", pid=22, cpu=0, ret=-14)
    ev("exec_commit", pid=22, cpu=0, old_root="0x50030000", new_root="0x50040000", old_mask=3, new_mask=3)
    ev("exec_el0", pid=22, cpu=0, root="0x50040000", mask=3)
    ev("wait_status", child_pid=22, returned_pid=22, status=10752)
    ev("final", roots=0, pages=100, asids=0)
    lines.append("[INFO] [user-runtime] PASS case=migration cpu_mask=3")
    lines.append("[selftest] done (failed=0)")
    return "\n".join(lines) + "\n"


def _good_product_trace():
    # Busybox ash shape (2026-11-21): banner once per interactive process
    # with a build timestamp, "# " root prompt (FEATURE_EDITING_FANCY_PROMPT
    # off + geteuid()==0), prompt+echoed-input merged into one line.
    return (
        "[INFO] [boot-5] init-created pid=1\n"
        "[INFO] init: inittab loaded\n"
        "BusyBox v1.36.1 (2026-11-21 00:00:00 CST) built-in shell (ash)\n"
        "# echo hi\n"
        "hi\n"
        "# exit\n"
        "BusyBox v1.36.1 (2026-11-21 00:00:00 CST) built-in shell (ash)\n"
        "# "
    )


def _good_fp_trace():
    # USER_RUNTIME_CASE=fp shape: same product boot, but the shell runs
    # /bin/test_fp and its standalone PASS line is the required evidence.
    return (
        "[INFO] [boot-5] init-created pid=1\n"
        "[INFO] init: inittab loaded\n"
        "BusyBox v1.36.1 (2026-11-21 00:00:00 CST) built-in shell (ash)\n"
        "# /bin/test_fp\n"
        "test_fp: PASS\n"
        "# exit\n"
        "BusyBox v1.36.1 (2026-11-21 00:00:00 CST) built-in shell (ash)\n"
        "# "
    )


def _good_map_shared_trace():
    # USER_RUNTIME_CASE=map-shared shape: 2-core product boot, the shell
    # runs /bin/test_map_shared, its standalone PASS line is the sole
    # success evidence, then the shell respawns.
    return (
        "[INFO] [boot-5] init-created pid=1\n"
        "[INFO] init: inittab loaded\n"
        "BusyBox v1.36.1 (2026-11-22 00:00:00 CST) built-in shell (ash)\n"
        "# /bin/test_map_shared\n"
        "test_map_shared: PASS\n"
        "# exit\n"
        "BusyBox v1.36.1 (2026-11-22 00:00:00 CST) built-in shell (ash)\n"
        "# "
    )


class MapSharedRuntimeTests(unittest.TestCase):
    def test_valid_map_shared_trace_passes(self):
        ok, errors = _aarch64_user_runtime__runner.parse_map_shared_evidence(_good_map_shared_trace())
        self.assertTrue(ok, errors)
        self.assertEqual(errors, [])

    def test_broken_map_shared_evidence_fails(self):
        """Every broken map-shared trace must be rejected.

        One subTest per broken shape:

        * the "test_map_shared: PASS" line is missing;
        * the PASS line is duplicated;
        * the PASS line is replaced by a FAIL line;
        * the shell prompt is not respawned after the probe;
        * the boot evidence (init-created pid=1) is missing.
        """
        cases = [
            ("missing-pass", "test_map_shared: PASS\n", "", -1,
             ("test_map_shared: PASS",)),
            ("duplicate-pass", "# exit\n", "test_map_shared: PASS\n# exit\n",
             -1, ("duplicate",)),
            ("fail-line", "test_map_shared: PASS\n",
             "test_map_shared: FAIL p1-uaccess-visible\n", -1,
             ("FAIL line observed",)),
            ("respawn-required",
             "BusyBox v1.36.1 (2026-11-22 00:00:00 CST) built-in shell (ash)\n"
             "# ",
             "", -1, ("respawn",)),
            ("boot-evidence-required", "init-created pid=1\n", "", -1,
             ("pid 1", "init-created")),
        ]
        for name, old, new, count, expected in cases:
            with self.subTest(case=name):
                text = _good_map_shared_trace().replace(old, new, count)
                ok, errors = _aarch64_user_runtime__runner.parse_map_shared_evidence(text)
                self.assertFalse(ok)
                self.assertTrue(
                    any(any(sub in e for sub in expected) for e in errors),
                    errors)

    def test_map_shared_command_echo_only_fails(self):
        # The shell echo of the typed command is NOT evidence: a trace
        # with only the echoed command (no probe output) must fail.
        text = _good_map_shared_trace().replace("test_map_shared: PASS\n", "")
        ok, errors = _aarch64_user_runtime__runner.parse_map_shared_evidence(text)
        self.assertFalse(ok)

    def test_map_shared_echoed_commands_do_not_count_as_prompts(self):
        # A trace whose only "# " occurrences are the shell ECHOING the
        # typed commands (no bare prompt after respawn) must fail: the
        # prompt count is anchored on bare prompt lines, not substrings.
        text = (
            "[INFO] [boot-5] init-created pid=1\n"
            "[INFO] init: inittab loaded\n"
            "BusyBox v1.36.1 (2026-11-22 00:00:00 CST) built-in shell (ash)\n"
            "# /bin/test_map_shared\n"
            "test_map_shared: PASS\n"
            "# exit\n"
            "BusyBox v1.36.1 (2026-11-22 00:00:00 CST) built-in shell (ash)\n"
            "# /bin/echo never-typed\n"
        )
        ok, errors = _aarch64_user_runtime__runner.parse_map_shared_evidence(text)
        self.assertFalse(ok)
        self.assertTrue(any("prompt" in e for e in errors), errors)

    def test_map_shared_runs_on_two_cpus(self):
        self.assertEqual(_aarch64_user_runtime__runner.boot_cpus_for("map-shared"), 2)
        self.assertEqual(_aarch64_user_runtime__runner.boot_cpus_for("irq"), 1)
        self.assertEqual(_aarch64_user_runtime__runner.boot_cpus_for("smp"), 2)
        self.assertEqual(_aarch64_user_runtime__runner.boot_cpus_for("product"), 1)

    def test_map_shared_uses_product_image_paths(self):
        self.assertIn("map-shared", _aarch64_user_runtime__runner.PRODUCT_IMAGE_CASES)
        self.assertIn("product", _aarch64_user_runtime__runner.PRODUCT_IMAGE_CASES)
        self.assertIn("fp", _aarch64_user_runtime__runner.PRODUCT_IMAGE_CASES)

    def test_writable_flag_defaults_off_and_pflash_stays_ro(self):
        base = [
            "--image", "/tmp/orig.img",
            "--firmware", "/tmp/fw.code",
        ]
        cmd = _aarch64_user_runtime__runner.qemu_command("qemu-system-aarch64", 2,
                                  "/tmp/run-copy.img", "/tmp/fw.code",
                                  "/tmp/dev.dtb")
        disk_args = [a for a in cmd if a.startswith("if=none,")]
        self.assertEqual(len(disk_args), 1)
        self.assertIn("readonly=on", disk_args[0])
        self.assertIn("file=/tmp/run-copy.img", disk_args[0])
        pflash = [a for a in cmd if a.startswith("if=pflash,")]
        self.assertTrue(all("readonly=on" in a for a in pflash))

        cmd_w = _aarch64_user_runtime__runner.qemu_command("qemu-system-aarch64", 2,
                                    "/tmp/run-copy.img", "/tmp/fw.code",
                                    "/tmp/dev.dtb", writable=True)
        disk_w = [a for a in cmd_w if a.startswith("if=none,")]
        self.assertEqual(len(disk_w), 1)
        self.assertIn("readonly=off", disk_w[0])
        self.assertIn("file=/tmp/run-copy.img", disk_w[0])
        # The ORIGINAL image path never appears as a writable drive.
        self.assertNotIn("file=/tmp/orig.img", " ".join(cmd_w))
        pflash_w = [a for a in cmd_w if a.startswith("if=pflash,")]
        self.assertTrue(all("readonly=on" in a for a in pflash_w))

    def test_run_aarch64_uefi_disk_is_writable_ephemeral(self):
        # `make run` boots full userspace (ospkg recover needs a writable
        # rootfs).  The disk must not be readonly=on; -snapshot keeps the
        # built image byte-for-byte unchanged while letting guest writes
        # land in a temporary overlay.
        run_mk = (_aarch64_user_runtime___ROOT / "mk" / "components" / "run.mk").read_text(encoding="utf-8")
        self.assertIn("-drive if=none,file=$(DISK_IMG),format=raw,id=disk", run_mk)
        self.assertNotIn(
            "-drive if=none,file=$(DISK_IMG),format=raw,readonly=on,id=disk",
            run_mk,
        )
        # Pin the full QEMU arg tail: -snapshot (ephemeral writes),
        # -serial stdio and -no-reboot are all load-bearing, and the
        # display value uses the gtk zoom-to-fit wrapper (shared with the
        # x86 QEMU_COMMON_ARGS form; $(comma) is defined in run.mk).
        # show-cursor=on keeps the pointer visible in the GTK window even
        # in absolute-pointer / grab states (GDK_BLANK_CURSOR otherwise).
        self.assertIn(
            "-snapshot -serial stdio -display "
            "$(if $(filter gtk,$(DISPLAY)),gtk$(comma)zoom-to-fit=off$(comma)show-cursor=on,$(DISPLAY)) "
            "-no-reboot",
            run_mk,
            "run-aarch64-uefi must keep -snapshot/-serial stdio/-no-reboot "
            "and the gtk zoom-to-fit+show-cursor display wrapper",
        )

    def test_other_cases_drive_stays_readonly(self):
        # The product/fp cases keep their readonly single drive: the
        # writable parameter exists only for the map-shared copy.
        for cpus in (1, 2, 8):
            cmd = _aarch64_user_runtime__runner.qemu_command("qemu-system-aarch64", cpus,
                                      "/tmp/orig.img", "/tmp/fw.code",
                                      "/tmp/dev.dtb")
            disk_args = [a for a in cmd if a.startswith("if=none,")]
            self.assertEqual(len(disk_args), 1)
            self.assertIn("readonly=on", disk_args[0])

    def test_map_shared_audit_elf_uses_product_branch(self):
        # The product ELF must carry no test symbols: map-shared audits
        # the same forbidden prefixes as product/fp (not the selftest
        # required-symbol branch).
        self.assertIn("map-shared", _aarch64_user_runtime__runner.PRODUCT_IMAGE_CASES)
        errors = _aarch64_user_runtime__runner.audit_elf("/nonexistent.elf", "llvm-nm",
                                  case="map-shared")
        self.assertTrue(errors)
        self.assertFalse(any("required symbol" in e for e in errors))


class UserRuntimeEvidenceTests(unittest.TestCase):
    def test_valid_irq_trace_passes(self):
        ok, errors = _aarch64_user_runtime__runner.parse_user_runtime_evidence(_good_irq_trace(), "irq")
        self.assertTrue(ok, errors)
        self.assertEqual(errors, [])

    def test_valid_asid_trace_passes(self):
        ok, errors = _aarch64_user_runtime__runner.parse_user_runtime_evidence(_good_asid_trace(), "asid")
        self.assertTrue(ok, errors)
        self.assertEqual(errors, [])

    def test_missing_asid_samples_fails(self):
        text = _good_asid_trace().replace(
            "[INFO] [user-runtime] asid-samples asid_a=1 asid_b=2 "
            "clean_switches=4 full_flushes=0 reused=1\n",
            "",
        )
        ok, errors = _aarch64_user_runtime__runner.parse_user_runtime_evidence(text, "asid")
        self.assertFalse(ok)
        self.assertTrue(any("asid-samples" in e for e in errors), errors)

    def test_duplicate_required_record_fails(self):
        dup = _good_irq_trace() + "[INFO] [user-runtime] PASS case=irq cpu_mask=1\n"
        ok, errors = _aarch64_user_runtime__runner.parse_user_runtime_evidence(dup, "irq")
        self.assertFalse(ok)
        self.assertTrue(any("duplicate" in e for e in errors), errors)

    def test_missing_samples_fails(self):
        text = _good_irq_trace().replace(
            "[INFO] [user-runtime] irq-samples eoi_a=3 eoi_b=4 "
            "switch_resume_a=2 switch_resume_b=2\n",
            "",
        )
        ok, errors = _aarch64_user_runtime__runner.parse_user_runtime_evidence(text, "irq")
        self.assertFalse(ok)
        self.assertTrue(any("irq-samples" in e for e in errors), errors)

    def test_fatal_line_fails(self):
        text = _good_irq_trace() + "[aarch64-sync] FATAL mpidr=0x0\n"
        ok, errors = _aarch64_user_runtime__runner.parse_user_runtime_evidence(text, "irq")
        self.assertFalse(ok)
        self.assertTrue(any("fatal" in e.lower() for e in errors), errors)

    def test_valid_smp_trace_passes(self):
        ok, errors = _aarch64_user_runtime__runner.parse_user_runtime_evidence(_good_smp_trace(), "smp")
        self.assertTrue(ok, errors)
        self.assertEqual(errors, [])

    def test_smp_wrong_child_cpu_fails(self):
        text = _good_smp_trace().replace("child_cpu=1", "child_cpu=0")
        ok, errors = _aarch64_user_runtime__runner.parse_user_runtime_evidence(text, "smp")
        self.assertFalse(ok)
        self.assertTrue(any("child_cpu=1" in e for e in errors), errors)

    def test_smp_cow_last_free_mismatch_fails(self):
        text = _good_smp_trace().replace("cow_last_free=1", "cow_last_free=2")
        ok, errors = _aarch64_user_runtime__runner.parse_user_runtime_evidence(text, "smp")
        self.assertFalse(ok)
        self.assertTrue(any("cow_last_free=1" in e for e in errors), errors)

    def test_valid_product_trace_passes(self):
        ok, errors = _aarch64_user_runtime__runner.parse_product_boot_evidence(
            _good_product_trace(), check_shell_io=True
        )
        self.assertTrue(ok, errors)
        self.assertEqual(errors, [])

    def test_product_missing_hi_fails(self):
        text = _good_product_trace().replace("hi\n", "")
        ok, errors = _aarch64_user_runtime__runner.parse_product_boot_evidence(text, check_shell_io=True)
        self.assertFalse(ok)
        self.assertTrue(any("hi" in e for e in errors), errors)

    def test_smp_missing_explicit_pin_fails(self):
        text = "\n".join(
            l for l in _good_smp_trace().splitlines() if "explicit_pin" not in l
        ) + "\n"
        ok, errors = _aarch64_user_runtime__runner.parse_user_runtime_evidence(text, "smp")
        self.assertFalse(ok)
        self.assertTrue(any("explicit_pin" in e for e in errors), errors)

    def test_valid_migration_trace_passes(self):
        ok, errors = _aarch64_user_runtime__runner.parse_user_runtime_evidence(_good_migration_trace(), "migration")
        self.assertTrue(ok, errors)
        self.assertEqual(errors, [])

    def test_migration_deleted_line_fails(self):
        text = "\n".join(
            l for l in _good_migration_trace().splitlines() if "kind=el0_after move_id=1" not in l
        ) + "\n"
        ok, errors = _aarch64_user_runtime__runner.parse_user_runtime_evidence(text, "migration")
        self.assertFalse(ok)

    def test_migration_duplicate_seq_fails(self):
        lines = _good_migration_trace().splitlines()
        dup_line = next(l for l in lines if "kind=old_load" in l)
        text = "\n".join(lines[:-2] + [dup_line] + lines[-2:]) + "\n"
        ok, errors = _aarch64_user_runtime__runner.parse_user_runtime_evidence(text, "migration")
        self.assertFalse(ok)

    def test_broken_migration_trace_fails(self):
        """Every broken migration trace must be rejected.

        One subTest per broken shape:

        * the migration runs in the wrong direction;
        * an SGI is taken inside the idle window;
        * the software uaccess path is used instead of the hardware fault;
        * the migrated data does not match.
        """
        cases = [
            ("wrong-direction", "src=0 dst=1", "src=1 dst=0", -1),
            ("sgi-in-idle-window",
             "kind=idle_take cpu=1 sgi=0", "kind=idle_take cpu=1 sgi=1", -1),
            ("software-uaccess-instead-of-hw-fault",
             "ec=0x24 fsc=0xf", "ec=0x15 fsc=0x0", -1),
            ("data-mismatch", "data=0x3333", "data=0x1111", 1),
        ]
        for name, old, new, count in cases:
            with self.subTest(case=name):
                text = _good_migration_trace().replace(old, new, count)
                ok, errors = _aarch64_user_runtime__runner.parse_user_runtime_evidence(
                    text, "migration")
                self.assertFalse(ok)

    def test_migration_pa_or_tag_mismatch_fails(self):
        text = _good_migration_trace().replace(
            'kind=new_load pid=21 cpu=0 root=0x50010000 asid=2 va=0x40000000 pa=0x50020000',
            'kind=new_load pid=21 cpu=0 root=0x50010000 asid=2 va=0x40000000 pa=0x50001000',
        )
        ok, errors = _aarch64_user_runtime__runner.parse_user_runtime_evidence(text, "migration")
        self.assertFalse(ok)

        text_tag0 = _good_migration_trace().replace("asid=2", "asid=0")
        ok2, _ = _aarch64_user_runtime__runner.parse_user_runtime_evidence(text_tag0, "migration")
        self.assertFalse(ok2)

    def test_migration_delayed_tlbi_or_full_flush_fails(self):
        lines = _good_migration_trace().splitlines()
        i_tlbi = next(i for i, l in enumerate(lines) if "kind=tlbi_done" in l and "tx=1" in l)
        i_leaf = next(i for i, l in enumerate(lines) if "kind=edit_leaf" in l and "tx=1" in l)
        lines[i_tlbi], lines[i_leaf] = lines[i_leaf], lines[i_tlbi]
        ok, _ = _aarch64_user_runtime__runner.parse_user_runtime_evidence("\n".join(lines) + "\n", "migration")
        self.assertFalse(ok)

        lines2 = _good_migration_trace().splitlines()
        lines2.insert(i_leaf + 1, "[INFO] [user-runtime] migration-event seq=999 kind=full_flush pid=21 cpu=0 root=0x50010000 asid=2")
        ok2, _ = _aarch64_user_runtime__runner.parse_user_runtime_evidence("\n".join(lines2) + "\n", "migration")
        self.assertFalse(ok2)

    def test_migration_pass_before_final_fails(self):
        lines = _good_migration_trace().splitlines()
        i_fin = next(i for i, l in enumerate(lines) if "kind=final" in l)
        i_pass = next(i for i, l in enumerate(lines) if "PASS case=migration" in l)
        lines[i_fin], lines[i_pass] = lines[i_pass], lines[i_fin]
        ok, _ = _aarch64_user_runtime__runner.parse_user_runtime_evidence("\n".join(lines) + "\n", "migration")
        self.assertFalse(ok)

    def test_product_audit_forbids_mig_prefixes(self):
        self.assertIn("aarch64_user_mig_", _aarch64_user_runtime__runner.FORBIDDEN_PRODUCT_PREFIXES)
        self.assertIn("aarch64_sched_tick_mig_", _aarch64_user_runtime__runner.FORBIDDEN_PRODUCT_PREFIXES)
        self.assertIn("aarch64_asid_test_", _aarch64_user_runtime__runner.FORBIDDEN_PRODUCT_PREFIXES)

    def test_valid_fp_trace_passes(self):
        ok, errors = _aarch64_user_runtime__runner.parse_product_boot_evidence(
            _good_fp_trace(), check_shell_io=True, test_fp_pass=True
        )
        self.assertTrue(ok, errors)
        self.assertEqual(errors, [])

    def test_fp_missing_pass_line_fails(self):
        text = _good_fp_trace().replace("test_fp: PASS\n", "")
        ok, errors = _aarch64_user_runtime__runner.parse_product_boot_evidence(
            text, check_shell_io=True, test_fp_pass=True
        )
        self.assertFalse(ok)
        self.assertTrue(any("test_fp: PASS" in e for e in errors), errors)

    def test_fp_trace_without_pass_fails_plain_parse(self):
        # The fp trace has no "hi" line: the plain product parse must
        # not accept it (the two shells are distinguished by the flag).
        ok, errors = _aarch64_user_runtime__runner.parse_product_boot_evidence(
            _good_fp_trace(), check_shell_io=True
        )
        self.assertFalse(ok)

    def _good_itimer_trace(self, cpus=1, with_trace=False):
        trace_line = ""
        if with_trace:
            if cpus == 1:
                trace_line = "[100] [INFO ] itimer-trace: fire cpu=0 bsp_idle=1 pid=10 owner_cpu=0 pre_state=2\n"
            else:
                trace_line = "[100] [INFO ] itimer-trace: fire cpu=0 bsp_idle=0 pid=10 owner_cpu=1 pre_state=2\n"
        return (
            "[boot-5] init-created pid=1\n"
            "init: phase SYSINIT\n"
            "BusyBox v1.36.1 (2026-11-28) built-in shell (ash)\n"
            "# echo hi\n"
            "hi\n"
            "# /bin/itimer_probe; echo itimer-probe-exit=$?\n"
            + trace_line +
            "itimer-probe: real_handler pid=10 sig=14 count=1 PASS\n"
            "itimer-probe: real_default pid=11 sig=14 PASS\n"
            "itimer-probe: virtual pid=12 sig=26 count=1 PASS\n"
            "itimer-probe: prof pid=13 sig=27 count=1 PASS\n"
            "itimer-probe: getitimer PASS\n"
            "itimer-probe: alarm_old prev1=0 prev2=3 prev3=1 PASS\n"
            "itimer-probe: PASS\n"
            "itimer-probe-exit=0\n"
            "# exit\n"
            "BusyBox v1.36.1 (2026-11-28) built-in shell (ash)\n"
            "# \n"
        )

    def test_itimer_case_registered_as_product_image(self):
        self.assertIn("itimer", _aarch64_user_runtime__runner.PRODUCT_IMAGE_CASES)

    def test_valid_itimer_1cpu_and_2cpu_pass(self):
        for cpus in (1, 2):
            text = self._good_itimer_trace(cpus=cpus, with_trace=False)
            ok, errors = _aarch64_user_runtime__runner.parse_product_boot_evidence(text, check_shell_io=True)
            self.assertTrue(ok, errors)
            ok2, errors2 = _aarch64_user_runtime__runner.parse_itimer_product_evidence(text, cpus=cpus, require_trace=False)
            self.assertTrue(ok2, errors2)

    def test_valid_itimer_with_trace_1cpu_and_2cpu_pass(self):
        for cpus in (1, 2):
            text = self._good_itimer_trace(cpus=cpus, with_trace=True)
            ok, errors = _aarch64_user_runtime__runner.parse_itimer_product_evidence(text, cpus=cpus, require_trace=True)
            self.assertTrue(ok, errors)

    def test_itimer_missing_probe_or_nonzero_exit_fails(self):
        text = self._good_itimer_trace(cpus=1).replace("itimer-probe: getitimer PASS\n", "")
        ok, _ = _aarch64_user_runtime__runner.parse_itimer_product_evidence(text, cpus=1, require_trace=False)
        self.assertFalse(ok)

        text_bad_exit = self._good_itimer_trace(cpus=1).replace("itimer-probe-exit=0", "itimer-probe-exit=1")
        ok, _ = _aarch64_user_runtime__runner.parse_itimer_product_evidence(text_bad_exit, cpus=1, require_trace=False)
        self.assertFalse(ok)

    def test_itimer_trace_missing_or_mismatched_evidence_fails(self):
        # Missing trace when required
        ok, _ = _aarch64_user_runtime__runner.parse_itimer_product_evidence(
            self._good_itimer_trace(cpus=1, with_trace=False), cpus=1, require_trace=True
        )
        self.assertFalse(ok)

        # Mismatched PID on 1-CPU
        text_bad_pid = self._good_itimer_trace(cpus=1, with_trace=True).replace("pid=10 owner_cpu=0", "pid=99 owner_cpu=0")
        ok, _ = _aarch64_user_runtime__runner.parse_itimer_product_evidence(text_bad_pid, cpus=1, require_trace=True)
        self.assertFalse(ok)

        # 2-CPU trace with owner_cpu=0 (not on AP) fails
        text_no_ap = self._good_itimer_trace(cpus=2, with_trace=True).replace("owner_cpu=1", "owner_cpu=0")
        ok, _ = _aarch64_user_runtime__runner.parse_itimer_product_evidence(text_no_ap, cpus=2, require_trace=True)
        self.assertFalse(ok)

    def test_itimer_1cpu_enables_writable_stdin_and_respawns(self):
        recorded = []

        class _FakeSession:
            def __init__(self, profile, run_dir=None, *, timeout_s=None):
                recorded.append((profile, profile.serial_stdin))
                self.profile = profile
                self.argv = ["qemu-system-aarch64"]
                self.text = ""
                self.timed_out = False
                self.returncode = None
                self.stopped_by_runner = True
                self.sent = []

            def build_command(self):
                return list(self.argv)

            def start(self):
                self.text = (
                    "[boot-5] init-created pid=1\n"
                    "init: phase SYSINIT\n"
                    "BusyBox v1.36.1 (2026-11-28) built-in shell (ash)\n"
                    "# \n"
                )

            def wait_for(self, pred):
                return pred(self.text)

            def send(self, data):
                self.sent.append(data)
                if data == b"echo hi\n":
                    self.text += "echo hi\nhi\n# \n"
                elif b"/bin/itimer_probe" in data:
                    self.text += (
                        "itimer-probe: real_handler pid=10 sig=14 count=1 PASS\n"
                        "itimer-probe: real_default pid=11 sig=14 PASS\n"
                        "itimer-probe: virtual pid=12 sig=26 count=1 PASS\n"
                        "itimer-probe: prof pid=13 sig=27 count=1 PASS\n"
                        "itimer-probe: getitimer PASS\n"
                        "itimer-probe: alarm_old prev1=0 prev2=3 prev3=1 PASS\n"
                        "itimer-probe: PASS\n"
                        "itimer-probe-exit=0\n"
                        "# \n"
                    )
                elif data == b"exit\n":
                    self.text += "BusyBox v1.36.1 (2026-11-28) built-in shell (ash)\n# \n"

            def observe(self, _): pass
            def stop(self): pass
            def close(self): pass

        import tempfile
        from pathlib import Path
        args = type("Args", (), {
            "case": "itimer", "qemu": "qemu-system-aarch64",
            "image": "disk.img", "firmware": "QEMU_EFI.fd", "itimer_trace": False,
        })()
        orig = _aarch64_user_runtime__runner.MachineSession
        _aarch64_user_runtime__runner.MachineSession = _FakeSession
        try:
            with tempfile.TemporaryDirectory() as td:
                ok, errs, _, _, _, _ = _aarch64_user_runtime__runner._run_product_cpu(
                    args, 1, None, Path(td), 60.0, 1.0, lambda q, d, c: Path(d) / "dtb"
                )
        finally:
            _aarch64_user_runtime__runner.MachineSession = orig
        self.assertTrue(ok, errs)
        self.assertTrue(recorded[0][1], "1-CPU itimer must enable serial_stdin")


class DynamicSmpProductMatrixContractTests(unittest.TestCase):
    """The CPU matrix must reach argparse as SEPARATE integer tokens.

    ``--smp-matrix`` uses ``nargs="+"`` + ``type=int``; a quoted
    ``"16 65"`` is a single argv word and argparse rejects it with
    ``invalid int value``.  Regression for the Task 12c acceptance
    failure: the Makefile previously quoted ``$(AARCH64_SMP_MATRIX)``.
    """

    def test_make_passes_matrix_as_separate_tokens(self):
        if shutil.which("make") is None:
            self.skipTest("make is unavailable")
        proc = subprocess.run(
            ["make", "PROFILE=aarch64-clang", "test-aarch64",
             "MODE=user-runtime", "USER_RUNTIME_CASE=dynamic-smp-product",
             "AARCH64_GIC_VERSION=3", "AARCH64_SMP_MATRIX=16 65", "-n"],
            cwd=str(_aarch64_user_runtime___ROOT), capture_output=True, text=True, timeout=180)
        self.assertEqual(
            proc.returncode, 0,
            f"make dry run failed: rc={proc.returncode}\n"
            f"stderr:\n{proc.stderr[-2000:]}")
        # Join make's backslash-newline continuations so the printed
        # python3 argv becomes one whitespace-normalized command line.
        flattened = " ".join(proc.stdout.replace("\\\n", " ").split())
        self.assertIn("--smp-matrix 16 65", flattened)
        self.assertNotIn('--smp-matrix "16 65"', flattened)


# ==========================================================================
# Merged from qemutests/test_aarch64_serror.py
# ==========================================================================

import sys
import tempfile
import unittest
from argparse import Namespace
from pathlib import Path
from unittest import mock


_aarch64_serror___ROOT = Path(__file__).resolve().parents[1]
if str(_aarch64_serror___ROOT) not in sys.path:
    sys.path.insert(0, str(_aarch64_serror___ROOT))

from qemutests import aarch64_serror as _aarch64_serror__runner  # noqa: E402


def _make_log(
    origin: str = "el1h",
    mpidr: str = "0000000080000000",
    esr: str = "00000000be000055",
    elr: int = 0xFFFF000040081234,
    spsr: int = 0x245,
    far: str = "n/a",
    daif0: str = "[aarch64-serror-test] daif cpu=0 a=0 i=1",
    daif1: str = "[aarch64-serror-test] daif cpu=1 a=0 i=1",
    armed_origin: str | None = None,
    armed_mpidr: str | None = None,
    fatal_first: bool = False,
    extra_after: str = "",
) -> str:
    ao = armed_origin if armed_origin is not None else origin
    am = armed_mpidr if armed_mpidr is not None else mpidr
    armed_line = f"[aarch64-serror-test] armed origin={ao} mpidr=0x{am}"
    fatal_line = (
        f"[aarch64-serror] FATAL origin={origin} mpidr=0x{mpidr} "
        f"ec=0x2f esr=0x{esr} elr=0x{elr:016x} spsr=0x{spsr:016x} far={far}"
    )
    lines = [
        "UEFI: booting OS01",
        daif0,
        daif1,
        fatal_line if fatal_first else armed_line,
        armed_line if fatal_first else fatal_line,
        "====================== Kernel Stack Backtrace ======================",
        f"+---> address:0x{elr:016x} \t(no symbol)",
        "====================== End Kernel Stack Backtrace ======================",
    ]
    if extra_after:
        lines.append(extra_after)
    return "\n".join(lines) + "\n"


class TestSerrorEvidence(unittest.TestCase):
    ELR = 0xFFFF000040081234
    PARK_START = 0xFFFF000040082000
    PARK_SIZE = 0x10

    def test_valid_all_origins(self):
        for origin, spsr in (("el1t", 0x244), ("el1h", 0x245), ("el0t", 0x240)):
            log = _make_log(origin=origin, spsr=spsr, elr=self.ELR)
            self.assertTrue(
                _aarch64_serror__runner.serror_evidence(
                    log, origin, self.ELR, self.PARK_START + 4,
                    self.PARK_START, self.PARK_SIZE
                ),
                f"expected valid evidence for {origin}",
            )

    def test_broken_serror_evidence_fails(self):
        """Every broken SError evidence shape must be rejected.

        One subTest per broken shape:

        * the CPU 1 DAIF line is missing;
        * the origin does not match the armed origin;
        * the armed MPIDR does not match the fatal MPIDR;
        * the FATAL line precedes the armed line;
        * a second FATAL line follows the backtrace.
        """
        duplicate_fatal = (
            "[aarch64-serror] FATAL origin=el1h mpidr=0x0000000080000000 "
            f"ec=0x2f esr=0x00000000be000055 elr=0x{self.ELR:016x} "
            "spsr=0x0000000000000245 far=n/a"
        )
        cases = [
            ("missing-cpu1-daif", {"daif1": ""}),
            ("wrong-origin", {"origin": "el1t", "spsr": 0x245}),
            ("mismatched-mpidr", {"armed_mpidr": "0000000080000001"}),
            ("fatal-before-armed", {"fatal_first": True}),
            ("duplicate-fatal", {"extra_after": duplicate_fatal}),
        ]
        for name, kwargs in cases:
            with self.subTest(case=name):
                log = _make_log(**kwargs)
                self.assertFalse(_aarch64_serror__runner.serror_evidence(
                    log, "el1h", self.ELR, self.PARK_START,
                    self.PARK_START, self.PARK_SIZE))

    def test_extra_or_missing_backtrace_frame_fails(self):
        base = _make_log(origin="el1h", spsr=0x245, elr=self.ELR)
        no_end = base.replace(
            "====================== End Kernel Stack Backtrace ======================\n",
            "",
        )
        self.assertFalse(_aarch64_serror__runner.serror_evidence(
            no_end, "el1h", self.ELR, self.PARK_START, self.PARK_START, self.PARK_SIZE
        ))
        two_frames = base.replace(
            "====================== End Kernel Stack Backtrace ======================\n",
            f"  +---> address:0x{self.ELR:016x} \t(no symbol)\n"
            "====================== End Kernel Stack Backtrace ======================\n",
        )
        self.assertFalse(_aarch64_serror__runner.serror_evidence(
            two_frames, "el1h", self.ELR, self.PARK_START, self.PARK_START, self.PARK_SIZE
        ))

    def test_broken_serror_variants_fail(self):
        """Every broken SError variant must be rejected.

        One subTest per broken shape:

        * the DAIF line has A set or I clear on either CPU;
        * the ESR, ELR, SPSR or FAR value does not match the fatal line;
        * a continuation or a synchronous FATAL follows the backtrace;
        * the parked PC lies outside the park range.
        """
        cases = [
            ("daif-a-set",
             {"daif0": "[aarch64-serror-test] daif cpu=0 a=1 i=1",
              "daif1": "[aarch64-serror-test] daif cpu=1 a=0 i=1"},
             self.PARK_START, None),
            ("daif-i-clear",
             {"daif0": "[aarch64-serror-test] daif cpu=0 a=0 i=1",
              "daif1": "[aarch64-serror-test] daif cpu=1 a=0 i=0"},
             self.PARK_START, None),
            ("wrong-esr", {"esr": "00000000be000056"}, self.PARK_START,
             "expected failure for {kwargs}"),
            ("wrong-elr", {"elr": self.ELR + 4}, self.PARK_START,
             "expected failure for {kwargs}"),
            ("wrong-spsr", {"spsr": 0x345}, self.PARK_START,
             "expected failure for {kwargs}"),
            ("wrong-far", {"far": "0x0000000000000000"}, self.PARK_START,
             "expected failure for {kwargs}"),
            ("continuation-after-backtrace",
             {"extra_after": "[aarch64-serror-test] returned"},
             self.PARK_START, None),
            ("sync-fatal-after-backtrace",
             {"extra_after":
              "[aarch64-sync] FATAL mpidr=0x0000000080000000 ec=0x25 "
              "esr=0x0000000096000007 elr=0x0000000000000000 "
              "spsr=0x00000000000003c5 far=n/a"},
             self.PARK_START, None),
            ("park-pc-below-range", {}, self.PARK_START - 4, None),
            ("park-pc-above-range", {}, self.PARK_START + self.PARK_SIZE,
             None),
        ]
        for name, kwargs, pc, msg_template in cases:
            with self.subTest(case=name):
                log = _make_log(**kwargs)
                msg = None
                if msg_template is not None:
                    msg = msg_template.format(kwargs=kwargs)
                self.assertFalse(_aarch64_serror__runner.serror_evidence(
                    log, "el1h", self.ELR, pc,
                    self.PARK_START, self.PARK_SIZE), msg)


class TestSerrorRunnerFailures(unittest.TestCase):
    def _run_with_mocks(self, *, text, timed_out=False, stopped_by_runner=True,
                        returncode=None, hmp_out="PC=ffff000040082004\n"):
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            fw = td_path / "fw.fd"
            img = td_path / "disk.img"
            elf = td_path / "kernel.elf"
            fw.write_bytes(b"fw")
            img.write_bytes(b"img")
            elf.write_bytes(b"elf")

            fake_session = mock.MagicMock()
            fake_session.text = text
            fake_session.timed_out = timed_out
            fake_session.stopped_by_runner = stopped_by_runner
            fake_session.returncode = returncode
            fake_session.qmp = None

            fake_qmp = mock.MagicMock()
            fake_qmp.execute.return_value = hmp_out

            args = Namespace(
                origin="el1h",
                firmware=str(fw),
                image=str(img),
                elf=str(elf),
                qemu="qemu-system-aarch64",
                log_dir=str(td_path / "logs"),
                build_dir=None,
                profile="aarch64-clang",
                timeout=5.0,
            )
            with mock.patch.object(_aarch64_serror__runner, "verify_image_kernel_sha256", return_value="abc"), \
                 mock.patch.object(_aarch64_serror__runner, "read_serror_elf_symbols",
                                   return_value=(0xFFFF000040081234, 0xFFFF000040082000, 0x10)), \
                 mock.patch.object(_aarch64_serror__runner, "QmpClient", return_value=fake_qmp), \
                 mock.patch.object(_aarch64_serror__runner, "MachineSession", return_value=fake_session):
                return _aarch64_serror__runner.run_case(args, build_dir=None, profile="aarch64-clang")

    def test_qemu_self_exited_fails(self):
        rc = self._run_with_mocks(
            text=_make_log(),
            stopped_by_runner=False,
            returncode=0,
        )
        self.assertNotEqual(0, rc)

    def test_unparseable_pc_fails(self):
        rc = self._run_with_mocks(
            text=_make_log(),
            hmp_out="NO_PC_HERE\n",
        )
        self.assertNotEqual(0, rc)

    def test_timeout_fails(self):
        rc = self._run_with_mocks(
            text="UEFI: booting OS01\n",
            timed_out=True,
        )
        self.assertNotEqual(0, rc)


# ==========================================================================
# Merged from qemutests/test_aarch64_network_boot.py
# ==========================================================================

import sys
import unittest
from pathlib import Path


_aarch64_network_boot___ROOT = Path(__file__).resolve().parents[1]
if str(_aarch64_network_boot___ROOT) not in sys.path:
    sys.path.insert(0, str(_aarch64_network_boot___ROOT))

from qemutests import aarch64_network_boot as _aarch64_network_boot__runner  # noqa: E402

_aarch64_network_boot__BOOT_HEAD = "\n".join([
    "[0.100] kernel: boot",
    "init-created pid=1",
    "init: phase SYSINIT",
    "",
])

SHELL_TAIL = "\n".join([
    "BusyBox v1.36.1 (2026-12-05 00:00:00 UTC) built-in shell (ash)",
    "# /bin/aarch64_net_boot_probe on 40001; echo aarch64-net-boot-exit=$?",
    "",
])

ON_NET = "\n".join([
    "net: registered eth0 (MAC 52:54:00:12:34:56, link up)",
    "virtio-net-mmio: eth0 @ 0xa003a00 MAC 52:54:00:12:34:56 irq=77 "
    "trigger=edge irq_mode=irq rxq=64 txq=64",
    "net: eth0 netif up",
    "net: eth0 dhcp_start rc=0",
    "net: stack online with 1 active adapter(s)",
    "",
])

ON_TAIL = "\n".join([
    "aarch64-net-boot: PASS mode=on",
    "aarch64-net-boot-exit=0",
    "",
])

OFF_NET = "\n".join([
    "net: no network devices registered, skipping stack start",
    "",
])

OFF_TAIL = "\n".join([
    "aarch64-net-boot: PASS mode=off",
    "aarch64-net-boot-exit=0",
    "",
])

_aarch64_network_boot__GOOD_HOST = {
    "port": 40001,
    "accepted": True,
    "received": "OS01-A64-REQUEST\n",
    "sent": "OS01-A64-REPLY\n",
    "guest_closed": True,
    "error": None,
}


def on_serial(net=ON_NET, tail=ON_TAIL, head=_aarch64_network_boot__BOOT_HEAD, shell=SHELL_TAIL):
    return head + net + shell + tail


def off_serial(net=OFF_NET, tail=OFF_TAIL, head=_aarch64_network_boot__BOOT_HEAD, shell=SHELL_TAIL):
    return head + net + shell + tail


class TestValidateSerial(unittest.TestCase):
    def test_on_positive(self):
        self.assertEqual([], _aarch64_network_boot__runner.validate_serial(on_serial(), "on"))

    def test_off_positive(self):
        self.assertEqual([], _aarch64_network_boot__runner.validate_serial(off_serial(), "off"))

    def test_on_wrong_order(self):
        reordered = "\n".join([
            "net: eth0 netif up",
            "net: registered eth0 (MAC 52:54:00:12:34:56, link up)",
            "virtio-net-mmio: eth0 @ 0xa003a00 MAC 52:54:00:12:34:56 irq=77 "
            "trigger=edge irq_mode=irq rxq=64 txq=64",
            "net: eth0 dhcp_start rc=0",
            "net: stack online with 1 active adapter(s)",
            "",
        ])
        errors = _aarch64_network_boot__runner.validate_serial(on_serial(net=reordered), "on")
        self.assertTrue(any("must precede" in err for err in errors), errors)

    def test_on_missing_pass_marker(self):
        errors = _aarch64_network_boot__runner.validate_serial(on_serial(tail="aarch64-net-boot-exit=0\n"), "on")
        self.assertTrue(any("PASS mode=on" in err for err in errors), errors)

    def test_on_duplicate_pass_marker(self):
        tail = ON_TAIL + "aarch64-net-boot: PASS mode=on\n"
        errors = _aarch64_network_boot__runner.validate_serial(on_serial(tail=tail), "on")
        self.assertTrue(any("duplicate" in err for err in errors), errors)

    def test_on_nonzero_dhcp(self):
        net = ON_NET.replace("net: eth0 dhcp_start rc=0", "net: eth0 dhcp_start rc=-1")
        errors = _aarch64_network_boot__runner.validate_serial(on_serial(net=net), "on")
        self.assertTrue(any("non-zero DHCP" in err for err in errors), errors)

    def test_on_wrong_mode_marker(self):
        errors = _aarch64_network_boot__runner.validate_serial(on_serial(tail=OFF_TAIL), "on")
        self.assertTrue(any("PASS mode=on" in err for err in errors), errors)
        self.assertTrue(any("mode=off" in err for err in errors), errors)

    def test_on_probe_echo_is_not_a_marker(self):
        echo = '# echo "aarch64-net-boot: PASS mode=on"\n'
        errors = _aarch64_network_boot__runner.validate_serial(on_serial(tail=echo + "aarch64-net-boot-exit=0\n"), "on")
        self.assertTrue(any("PASS mode=on" in err for err in errors), errors)

    def test_on_fatal_line(self):
        errors = _aarch64_network_boot__runner.validate_serial(
            on_serial(head=_aarch64_network_boot__BOOT_HEAD + "kernel panic: trapped\n"), "on")
        self.assertTrue(any("fatal" in err for err in errors), errors)

    def test_on_missing_exit_marker(self):
        errors = _aarch64_network_boot__runner.validate_serial(
            on_serial(tail="aarch64-net-boot: PASS mode=on\n"), "on")
        self.assertTrue(any("aarch64-net-boot-exit=0" in err for err in errors), errors)

    def test_on_nonzero_exit_marker(self):
        tail = "aarch64-net-boot: PASS mode=on\naarch64-net-boot-exit=1\n"
        errors = _aarch64_network_boot__runner.validate_serial(on_serial(tail=tail), "on")
        self.assertTrue(any("non-zero probe exit" in err for err in errors), errors)

    def test_on_no_device_skip_is_rejected(self):
        net = ON_NET + OFF_NET
        errors = _aarch64_network_boot__runner.validate_serial(on_serial(net=net), "on")
        self.assertTrue(any("no-device stack skip" in err for err in errors), errors)

    def test_off_rejects_network_evidence(self):
        errors = _aarch64_network_boot__runner.validate_serial(off_serial(net=ON_NET), "off")
        self.assertTrue(any("unexpected network evidence" in err for err in errors), errors)

    def test_off_missing_skip_marker(self):
        errors = _aarch64_network_boot__runner.validate_serial(off_serial(net=""), "off")
        self.assertTrue(any("no network devices registered" in err for err in errors), errors)


class TestHostEvidence(unittest.TestCase):
    def test_on_requires_host_record(self):
        errors = _aarch64_network_boot__runner.validate_run(on_serial(), "on", None)
        self.assertTrue(any("host TCP exchange record" in err for err in errors), errors)

    def test_on_with_good_host_record_passes(self):
        self.assertEqual([], _aarch64_network_boot__runner.validate_run(on_serial(), "on", _aarch64_network_boot__GOOD_HOST))

    def test_on_rejects_wrong_request(self):
        record = dict(_aarch64_network_boot__GOOD_HOST, received="OS01-A64-REQUEST")
        errors = _aarch64_network_boot__runner.validate_run(on_serial(), "on", record)
        self.assertTrue(any("host received" in err for err in errors), errors)

    def test_on_rejects_wrong_reply(self):
        record = dict(_aarch64_network_boot__GOOD_HOST, sent="OS01-A64-REPLY")
        errors = _aarch64_network_boot__runner.validate_run(on_serial(), "on", record)
        self.assertTrue(any("host sent" in err for err in errors), errors)

    def test_on_rejects_unaccepted_connection(self):
        record = dict(_aarch64_network_boot__GOOD_HOST, accepted=False, received="", sent="")
        errors = _aarch64_network_boot__runner.validate_run(on_serial(), "on", record)
        self.assertTrue(any("never accepted" in err for err in errors), errors)

    def test_on_rejects_service_error(self):
        record = dict(_aarch64_network_boot__GOOD_HOST, error="OSError('boom')")
        errors = _aarch64_network_boot__runner.validate_run(on_serial(), "on", record)
        self.assertTrue(any("host service failure" in err for err in errors), errors)

    def test_off_ignores_host_record(self):
        self.assertEqual([], _aarch64_network_boot__runner.validate_run(off_serial(), "off", None))


# ==========================================================================
# Merged from qemutests/test_aarch64_network_e2e.py
# ==========================================================================

import sys
import unittest
from pathlib import Path


_aarch64_network_e2e___ROOT = Path(__file__).resolve().parents[1]
if str(_aarch64_network_e2e___ROOT) not in sys.path:
    sys.path.insert(0, str(_aarch64_network_e2e___ROOT))

from qemutests import aarch64_network_e2e as _aarch64_network_e2e__runner  # noqa: E402

_aarch64_network_e2e__BOOT_HEAD = "\n".join([
    "[0.100] kernel: boot",
    "init-created pid=1",
    "init: phase SYSINIT",
    "",
])

SMP_LINES = "\n".join([
    "[smp] cpu=0 online mpidr=0x0",
    "[smp] cpu=1 online mpidr=0x1",
    "[smp] requested=2 online=2 status=PASS",
    "",
])

NET_IRQ = "\n".join([
    "net: registered eth0 (MAC 52:54:00:12:34:56, link up)",
    "virtio-net-mmio: eth0 @ 0xa003e00 MAC 52:54:00:12:34:56 irq=79 "
    "trigger=edge irq_mode=irq rxq=64 txq=64",
    "net: eth0 netif up",
    "net: eth0 dhcp_start rc=0",
    "net: stack online with 1 active adapter(s)",
    "",
])

NET_POLL = "\n".join([
    "virtio-net-mmio: 0xa003e00 irq=0 unavailable (-22); polling",
    "net: registered eth0 (MAC 52:54:00:12:34:56, link up)",
    "virtio-net-mmio: eth0 @ 0xa003e00 MAC 52:54:00:12:34:56 irq=0 "
    "trigger=none irq_mode=poll rxq=64 txq=64",
    "net: eth0 netif up",
    "net: eth0 dhcp_start rc=0",
    "net: stack online with 1 active adapter(s)",
    "",
])

NETTEST_ALL_PASS = "\n".join([
    "BusyBox v1.36.1 (2026-12-05 00:00:00 UTC) built-in shell (ash)",
    "# /bin/nettest; echo nettest-exit=$?; cat /proc/netstat; echo netstat-done",
    "[NET TEST] starting",
    "[NET TEST] DHCP: PASS",
    "[NET TEST] UDP: PASS",
    "[NET TEST] DNS: PASS",
    "[NET TEST] TCP: PASS",
    "[NET TEST] tcp_nonblock: PASS",
    "[NET TEST] shutdown: PASS",
    "[NET TEST] wget: PASS",
    "[NET TEST] socket_exit: PASS",
    "[NET TEST] sock_eintr: PASS",
    "[NET TEST] accept_ready",
    "[NET TEST] sock_accept_eintr: PASS",
    "[NET TEST] sock_masked: PASS",
    "Connecting to 10.0.2.2:18081 (10.0.2.2:18081)",
    "wget: download timed out",
    "[NET TEST] wget_stalled: PASS",
    "[NET TEST] RESULT: 12 passed, 0 failed",
    "nettest-exit=0",
    "",
])

NETSTAT_IRQ = "\n".join([
    "irq_wakes 59",
    "timer_wakes 66",
    "irq_rx_frames 52",
    "timer_rx_frames 0",
    "dev eth0 irq_mode=irq irq_count=59",
    "netstat-done",
    "",
])

NETSTAT_POLL = "\n".join([
    "irq_wakes 0",
    "timer_wakes 84",
    "irq_rx_frames 0",
    "timer_rx_frames 34",
    "dev eth0 irq_mode=poll irq_count=0",
    "netstat-done",
    "",
])

_aarch64_network_e2e__GOOD_HOST = {
    "accept_host_port": 40005,
    "accept_connected": True,
    "stalled_http_requested": True,
    "error": None,
}


def _up_irq_serial() -> str:
    return _aarch64_network_e2e__BOOT_HEAD + NET_IRQ + NETTEST_ALL_PASS + NETSTAT_IRQ


def _up_poll_serial() -> str:
    return _aarch64_network_e2e__BOOT_HEAD + NET_POLL + NETTEST_ALL_PASS + NETSTAT_POLL


def _smp_irq_serial() -> str:
    return _aarch64_network_e2e__BOOT_HEAD + SMP_LINES + NET_IRQ + NETTEST_ALL_PASS + NETSTAT_IRQ


class Aarch64NetworkE2ETests(unittest.TestCase):
    def test_up_irq_passes(self):
        self.assertEqual(
            _aarch64_network_e2e__runner.validate_run(_up_irq_serial(), "up-irq", _aarch64_network_e2e__GOOD_HOST), []
        )

    def test_up_poll_passes(self):
        self.assertEqual(
            _aarch64_network_e2e__runner.validate_run(_up_poll_serial(), "up-poll", _aarch64_network_e2e__GOOD_HOST), []
        )

    def test_smp_irq_passes(self):
        self.assertEqual(
            _aarch64_network_e2e__runner.validate_run(_smp_irq_serial(), "smp-irq", _aarch64_network_e2e__GOOD_HOST), []
        )

    def test_missing_dns_case_fails(self):
        text = _up_irq_serial().replace(
            "[NET TEST] DNS: PASS", "[NET TEST] DNS: FAIL"
        ).replace(
            "[NET TEST] RESULT: 12 passed, 0 failed",
            "[NET TEST] RESULT: 10 passed, 1 failed",
        ).replace("nettest-exit=0", "nettest-exit=1")
        errors = _aarch64_network_e2e__runner.validate_run(text, "up-irq", _aarch64_network_e2e__GOOD_HOST)
        self.assertTrue(any("DNS: PASS" in e for e in errors))
        self.assertTrue(any("12 passed, 0 failed" in e for e in errors))
        self.assertTrue(any("nettest-exit=1" in e for e in errors))

    def test_missing_download_timed_out_fails(self):
        text = _up_irq_serial().replace("wget: download timed out\n", "")
        errors = _aarch64_network_e2e__runner.validate_run(text, "up-irq", _aarch64_network_e2e__GOOD_HOST)
        self.assertTrue(any("download timed out" in e for e in errors))

    def test_missing_accept_ready_fails(self):
        text = _up_irq_serial().replace("[NET TEST] accept_ready\n", "")
        errors = _aarch64_network_e2e__runner.validate_run(text, "up-irq", _aarch64_network_e2e__GOOD_HOST)
        self.assertTrue(any("accept_ready" in e for e in errors))

    def test_host_missing_accept_or_stalled_fails(self):
        bad_accept = dict(_aarch64_network_e2e__GOOD_HOST, accept_connected=False)
        errors = _aarch64_network_e2e__runner.validate_run(_up_irq_serial(), "up-irq", bad_accept)
        self.assertTrue(any("hostfwd" in e for e in errors))

        bad_stalled = dict(_aarch64_network_e2e__GOOD_HOST, stalled_http_requested=False)
        errors = _aarch64_network_e2e__runner.validate_run(_up_irq_serial(), "up-irq", bad_stalled)
        self.assertTrue(any("stalled HTTP" in e for e in errors))

    def test_up_irq_rejects_zero_irq_attribution(self):
        text = _up_irq_serial().replace("irq_rx_frames 52", "irq_rx_frames 0")
        errors = _aarch64_network_e2e__runner.validate_run(text, "up-irq", _aarch64_network_e2e__GOOD_HOST)
        self.assertTrue(any("irq_rx_frames > 0" in e for e in errors))

        text2 = _up_irq_serial().replace("irq_count=59", "irq_count=0")
        errors2 = _aarch64_network_e2e__runner.validate_run(text2, "up-irq", _aarch64_network_e2e__GOOD_HOST)
        self.assertTrue(any("irq_count > 0" in e for e in errors2))

    def test_up_poll_rejects_irq_activity_or_zero_timer_rx(self):
        text = _up_poll_serial().replace("irq_wakes 0", "irq_wakes 2")
        errors = _aarch64_network_e2e__runner.validate_run(text, "up-poll", _aarch64_network_e2e__GOOD_HOST)
        self.assertTrue(any("irq_wakes == 0" in e for e in errors))

        text2 = _up_poll_serial().replace(
            "timer_rx_frames 34", "timer_rx_frames 0"
        )
        errors2 = _aarch64_network_e2e__runner.validate_run(text2, "up-poll", _aarch64_network_e2e__GOOD_HOST)
        self.assertTrue(any("timer_rx_frames > 0" in e for e in errors2))

        text3 = _up_poll_serial().replace(
            "virtio-net-mmio: 0xa003e00 irq=0 unavailable (-22); polling\n", ""
        )
        errors3 = _aarch64_network_e2e__runner.validate_run(text3, "up-poll", _aarch64_network_e2e__GOOD_HOST)
        self.assertTrue(any("unavailable (-22); polling" in e for e in errors3))

    def test_smp_irq_requires_secondary_cpu_online(self):
        text = _smp_irq_serial().replace("[smp] cpu=1 online mpidr=0x1\n", "")
        errors = _aarch64_network_e2e__runner.validate_run(text, "smp-irq", _aarch64_network_e2e__GOOD_HOST)
        self.assertTrue(any("cpu=1 online" in e for e in errors))

    def test_panic_line_fails(self):
        text = _up_irq_serial() + "KERNEL PANIC: late fault\n"
        errors = _aarch64_network_e2e__runner.validate_run(text, "up-irq", _aarch64_network_e2e__GOOD_HOST)
        self.assertTrue(any("fatal/panic" in e for e in errors))

    def test_strip_virtio_mmio_interrupts_dts(self):
        sample_dts = """\
/dts-v1/;
/ {
    pl011@9000000 {
        compatible = "arm,pl011";
        interrupts = <0x00 0x01 0x04>;
    };
    virtio_mmio@a003c00 {
        dma-coherent;
        interrupts = <0x00 0x2e 0x01>;
        reg = <0x00 0xa003c00 0x00 0x200>;
        compatible = "virtio,mmio";
    };
    virtio_mmio@a003e00 {
        dma-coherent;
        interrupts = <0x00 0x2f 0x01>;
        reg = <0x00 0xa003e00 0x00 0x200>;
        compatible = "virtio,mmio";
    };
};
"""
        patched, count = _aarch64_network_e2e__runner.strip_virtio_mmio_interrupts_dts(sample_dts)
        self.assertEqual(count, 2)
        self.assertIn("interrupts = <0x00 0x01 0x04>;", patched)
        self.assertNotIn("0x2e", patched)
        self.assertNotIn("0x2f", patched)

        with self.assertRaises(RuntimeError):
            _aarch64_network_e2e__runner.strip_virtio_mmio_interrupts_dts(
                "/ { pl011@9000000 { interrupts = <0 1 4>; }; };\n"
            )

    def test_parse_netstat(self):
        stats = _aarch64_network_e2e__runner.parse_netstat(NETSTAT_IRQ)
        self.assertEqual(stats["irq_wakes"], 59)
        self.assertEqual(stats["timer_wakes"], 66)
        self.assertEqual(stats["irq_rx_frames"], 52)
        self.assertEqual(stats["timer_rx_frames"], 0)
        self.assertEqual(
            stats["devs"]["eth0"], {"irq_mode": "irq", "irq_count": 59}
        )


# ==========================================================================
# Merged from qemutests/test_aarch64_systest.py
# ==========================================================================

import json
from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from qemutests import aarch64_systest



def _make_passing_trace(extra_cases: tuple[str, ...] = (), *, omit: set[str] | None = None) -> str:
    omit = omit or set()
    lines = ["[TEST] START v=1 suite=systest expected=18"]
    cases = [c for c in aarch64_systest.REQUIRED_CASES if c not in omit] + list(extra_cases)
    for case in cases:
        lines.append(f"[TEST] BEGIN {case}")
        lines.append(f"[TEST] PASS {case}")
    lines.append(
        f"[TEST] END suite=systest total={len(cases)} passed={len(cases)} failed=0 skipped=0"
    )
    return "\n".join(lines) + "\n"


class AArch64SystestTests(unittest.TestCase):
    def test_parse_passing_trace_requires_poll_and_select_cases(self):
        for case in ("poll", "select_basic", "select_timeout", "select_multifd"):
            self.assertIn(case, aarch64_systest.REQUIRED_CASES)

        parsed = aarch64_systest.parse_systest_output(_make_passing_trace())
        self.assertTrue(parsed["ok"])
        self.assertEqual(parsed["failed"], 0)
        self.assertEqual(parsed["passed"], len(aarch64_systest.REQUIRED_CASES))

    def test_parse_missing_required_case_fails(self):
        parsed = aarch64_systest.parse_systest_output(_make_passing_trace(omit={"poll"}))
        self.assertFalse(parsed["ok"])
        self.assertTrue(any("missing explicit [TEST] PASS poll" in e for e in parsed["errors"]))

    def test_parse_nonzero_failed_fails(self):
        trace = _make_passing_trace().replace("failed=0", "failed=1")
        parsed = aarch64_systest.parse_systest_output(trace)
        self.assertFalse(parsed["ok"])
        self.assertTrue(any("nonzero failed count" in e for e in parsed["errors"]))

    def test_parse_missing_end_summary_fails(self):
        parsed = aarch64_systest.parse_systest_output("[TEST] PASS poll\n")
        self.assertFalse(parsed["ok"])
        self.assertTrue(any("END summary" in e for e in parsed["errors"]))

    def test_main_sweeps_smp_matrix_and_writes_run_archives(self):
        seen_cpus: list[int] = []

        def fake_runner(*, qemu, cpus, memory, firmware, image, timeout):
            seen_cpus.append(cpus)
            cmd = aarch64_systest.build_qemu_cmd(
                qemu=qemu,
                cpus=cpus,
                memory=memory,
                firmware=firmware,
                image=image,
                dtb_path="/tmp/virt.dtb",
            )
            return _make_passing_trace(), cmd, 0, True

        with tempfile.TemporaryDirectory() as tmp:
            build_dir = Path(tmp) / "build"
            img = Path(tmp) / "disk.img"
            fw = Path(tmp) / "QEMU_EFI.fd"
            img.write_bytes(b"disk-bytes")
            fw.write_bytes(b"fw-bytes")

            rc = aarch64_systest.main(
                [
                    "--image", str(img),
                    "--firmware", str(fw),
                    "--cpus", "1", "2", "4",
                    "--build-dir", str(build_dir),
                    "--profile", "aarch64-clang",
                ],
                runner_fn=fake_runner,
            )
            self.assertEqual(rc, 0)
            self.assertEqual(seen_cpus, [1, 2, 4])

            suite_dir = build_dir / "logs" / "tests" / "aarch64-systest"
            run_dirs = sorted(suite_dir.iterdir())
            self.assertEqual(len(run_dirs), 3)

            reported_cpus = []
            for run_dir in run_dirs:
                result_json = json.loads((run_dir / "result.json").read_text(encoding="utf-8"))
                self.assertEqual(result_json["suite"], "aarch64-systest")
                self.assertEqual(result_json["status"], "PASS")
                self.assertEqual(result_json["profile"], "aarch64-clang")
                reported_cpus.append(result_json["cpu_count"])
                self.assertTrue((run_dir / "stdout.log").is_file())
            self.assertEqual(sorted(reported_cpus), [1, 2, 4])

    def test_parse_reports_last_case_when_the_run_was_truncated(self):
        """A run cut off before the [TEST] END summary must name the case it stopped at.

        The budget covers the whole suite, so a truncated leg has to be
        reported as such instead of looking like a guest defect.
        """
        trace = (
            "[TEST] BEGIN exec_dyn_link\n"
            "[TEST] PASS exec_dyn_link\n"
            "[TEST] BEGIN exec_dyn_libc\n"
        )
        parsed = aarch64_systest.parse_systest_output(trace)
        self.assertFalse(parsed["ok"])
        self.assertEqual(parsed["last_case"], "exec_dyn_libc")

    def test_default_timeout_covers_the_whole_suite(self):
        """The default budget must fit the whole suite on a loaded runner.

        The 149-case suite costs ~147 s on a loaded CI runner (CI run
        48804020413), so the default ceiling has to leave real headroom
        over that.
        """
        self.assertGreaterEqual(
            aarch64_systest.DEFAULT_TIMEOUT_S, 240,
            "the aarch64 systest budget must cover the whole suite",
        )

    def test_terminal_event_recognizes_suite_end(self):
        """systest emits suite_end; the runner must stop QEMU on it."""
        self.assertTrue(aarch64_systest.is_terminal_event({"ev": "suite_end"}))
        self.assertTrue(aarch64_systest.is_terminal_event({"ev": "end"}))
        self.assertTrue(aarch64_systest.is_terminal_event({"type": "end"}))
        self.assertFalse(aarch64_systest.is_terminal_event({"ev": "case_end"}))

    def test_main_stops_on_first_failing_cpu_count(self):
        seen_cpus: list[int] = []

        def fake_runner(*, qemu, cpus, memory, firmware, image, timeout):
            seen_cpus.append(cpus)
            if cpus == 2:
                return "[TEST] FAIL poll reason=timeout\n", ["qemu"], 0, True
            return _make_passing_trace(), ["qemu"], 0, True

        rc = aarch64_systest.main(
            [
                "--image", "/tmp/disk.img",
                "--firmware", "/tmp/fw.fd",
                "--cpus", "1", "2", "4",
            ],
            runner_fn=fake_runner,
        )
        self.assertEqual(rc, 1)
        self.assertEqual(seen_cpus, [1, 2])

    def test_build_qemu_cmd_uses_build_qemu_aarch64_for_gicv3_and_pvpanic(self):
        cmd = aarch64_systest.build_qemu_cmd(
            qemu="qemu-system-aarch64",
            cpus=2,
            memory=512,
            firmware="/tmp/fw.fd",
            image="/tmp/disk.img",
            dtb_path="/tmp/virt.dtb",
            gic_version=3,
            pvpanic=True,
            qmp_socket="/tmp/qmp.sock",
            testchan_log="/tmp/tc.log",
        )
        self.assertIn("virt,gic-version=3,acpi=off", cmd)
        self.assertIn("pvpanic-pci", cmd)
        self.assertIn("-qmp", cmd)
        self.assertIn("virtio-serial-device", cmd)

    def test_execute_qemu_boot_uses_machine_session_and_handles_panic(self):
        from unittest import mock

        captured_profiles = []

        class FakeQmp:
            def poll_events(self):
                return [{"event": "GUEST_PANICKED", "data": {"action": "pause"}}]

        class FakeReader:
            def poll(self):
                return []

        class FakeSession:
            def __init__(self, profile, run_dir=None):
                captured_profiles.append(profile)
                self.qmp = FakeQmp()
                self.reader = FakeReader()
                self.proc = None
                self.returncode = 0
                self.stopped_by_runner = True
                self.testchan_log = Path(run_dir) / "testchan.log"
                self.captured_reason = None

            def build_command(self):
                return ["qemu-system-aarch64", "-device", "pvpanic-pci"]

            def start(self):
                pass

            def read_serial(self):
                return "[COW TTY READY 0]\n"

            def write_serial(self, data):
                pass

            def capture_failure(self, reason, panic_event=None):
                self.captured_reason = reason
                return {"reason": reason, "panic_event": panic_event}

            def stop(self):
                pass

        with mock.patch.object(aarch64_systest.subprocess, "run"), \
             mock.patch.object(aarch64_systest, "MachineSession", FakeSession):
            text, cmd, rc, stopped = aarch64_systest._execute_qemu_boot(
                qemu="qemu-system-aarch64",
                cpus=2,
                memory=512,
                firmware="/tmp/fw.fd",
                image="/tmp/disk.img",
                timeout=10,
                gic_version=3,
            )
        self.assertEqual(len(captured_profiles), 1)
        prof = captured_profiles[0]
        self.assertEqual(prof.arch, "aarch64")
        self.assertTrue(prof.pvpanic)
        self.assertTrue(prof.serial_stdin)
        self.assertEqual(prof.gic_version, 3)
        self.assertTrue(stopped)
        self.assertIsNotNone(aarch64_systest._LAST_PANIC_EVENT)
        self.assertEqual(aarch64_systest._LAST_FORENSICS["reason"], "guest_panicked")


if __name__ == "__main__":
    import unittest
    unittest.main()
