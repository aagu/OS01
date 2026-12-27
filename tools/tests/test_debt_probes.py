#!/usr/bin/env python3
"""Unit and Make-integration tests for tools/debt_probes.py."""

from __future__ import annotations

import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))


def _query_make(
    target: str,
    *,
    profile: str,
    extra_args: list[str] | None = None,
    env: dict[str, str] | None = None,
) -> subprocess.CompletedProcess[str]:
    cmd = [
        "make",
        "-s",
        "--no-print-directory",
        "-C",
        str(ROOT),
        "OFFLINE=1",
        f"PROFILE={profile}",
        *(extra_args or []),
        target,
    ]
    return subprocess.run(cmd, capture_output=True, text=True, env=env, timeout=30)


def _parse_tsv(stdout: str, expected_tag: str) -> list[str]:
    items: list[str] = []
    for raw in stdout.splitlines():
        line = raw.strip()
        if not line:
            continue
        parts = raw.split("\t")
        assert len(parts) == 2 and parts[0] == expected_tag, f"bad TSV line: {raw!r}"
        items.append(parts[1])
    return items


class DebtProbeMakeIntegrationTests(unittest.TestCase):
    def test_image_inputs_base_and_selftest_and_fallback(self) -> None:
        # x86_64 base set resolves to config/inittab
        proc = _query_make("print-debt-image-inputs", profile="x86_64-clang", extra_args=["IMAGE_SET=base"])
        self.assertEqual(proc.returncode, 0, proc.stderr)
        vals = _parse_tsv(proc.stdout, "inittab")
        self.assertEqual(len(vals), 1)
        self.assertTrue(vals[0].endswith("config/inittab"), vals)

        # aarch64 base set resolves to config/inittab.aarch64
        proc = _query_make("print-debt-image-inputs", profile="aarch64-clang", extra_args=["IMAGE_SET=base"])
        self.assertEqual(proc.returncode, 0, proc.stderr)
        vals = _parse_tsv(proc.stdout, "inittab")
        self.assertEqual(len(vals), 1)
        self.assertTrue(vals[0].endswith("config/inittab.aarch64"), vals)

        # Unknown IMAGE_SET still resolves INITTAB_FILE when the set prereq succeeds
        proc = _query_make(
            "print-debt-image-inputs",
            profile="x86_64-clang",
            extra_args=["IMAGE_SET=__no_such_set__"],
        )
        if proc.returncode == 0:
            vals = _parse_tsv(proc.stdout, "inittab")
            self.assertEqual(len(vals), 1)
            self.assertTrue(vals[0].endswith("config/inittab"), vals)

        # x86_64 selftest uses config/inittab.selftest
        proc = _query_make(
            "print-debt-image-inputs",
            profile="x86_64-clang",
            extra_args=["KERNEL_SELFTEST=1"],
        )
        self.assertEqual(proc.returncode, 0, proc.stderr)
        vals = _parse_tsv(proc.stdout, "inittab")
        self.assertEqual(len(vals), 1)
        self.assertTrue(vals[0].endswith("config/inittab.selftest"), vals)

        # aarch64 selftest special manifest uses config/inittab (not inittab.aarch64)
        proc = _query_make(
            "print-debt-image-inputs",
            profile="aarch64-clang",
            extra_args=["KERNEL_SELFTEST=1"],
        )
        self.assertEqual(proc.returncode, 0, proc.stderr)
        vals = _parse_tsv(proc.stdout, "inittab")
        self.assertEqual(len(vals), 1)
        self.assertTrue(vals[0].endswith("config/inittab"), vals)
        self.assertFalse(vals[0].endswith("config/inittab.aarch64"), vals)

    def test_special_rules(self) -> None:
        # Normal x86_64 kernel
        proc = _query_make("print-debt-kernel-sources", profile="x86_64-clang")
        self.assertEqual(proc.returncode, 0, proc.stderr)
        x86_normal = set(_parse_tsv(proc.stdout, "source"))
        self.assertIn("arch/x86_64/trampoline.S", x86_normal)
        self.assertIn("core/kallsyms.c", x86_normal)
        self.assertNotIn("kallsyms.S", x86_normal)
        self.assertFalse(any(s.endswith("/kallsyms.S") for s in x86_normal))
        self.assertNotIn("selftest/fixtures/aarch64_user_task.S", x86_normal)
        self.assertNotIn("selftest/fixtures/aarch64_user_runtime.S", x86_normal)
        self.assertNotIn("selftest/fixtures/aarch64_user_migration.S", x86_normal)

        # Normal aarch64 kernel
        proc = _query_make("print-debt-kernel-sources", profile="aarch64-clang")
        self.assertEqual(proc.returncode, 0, proc.stderr)
        aa_normal = set(_parse_tsv(proc.stdout, "source"))
        self.assertIn("core/kallsyms.c", aa_normal)
        self.assertNotIn("arch/x86_64/trampoline.S", aa_normal)
        self.assertNotIn("selftest/fixtures/aarch64_user_task.S", aa_normal)
        self.assertNotIn("selftest/fixtures/aarch64_user_runtime.S", aa_normal)
        self.assertNotIn("selftest/fixtures/aarch64_user_migration.S", aa_normal)

        # x86_64 selftest adds selftest-only TUs
        proc = _query_make(
            "print-debt-kernel-sources",
            profile="x86_64-clang",
            extra_args=["KERNEL_SELFTEST=1"],
        )
        self.assertEqual(proc.returncode, 0, proc.stderr)
        x86_st = set(_parse_tsv(proc.stdout, "source"))
        self.assertIn("device/test_fault.c", x86_st)

        # aarch64 EL0 selftest includes aarch64_user_task.S and all EL0 fixtures
        proc = _query_make(
            "print-debt-kernel-sources",
            profile="aarch64-clang",
            extra_args=["KERNEL_SELFTEST=1", "AARCH64_EL0_TEST=1"],
        )
        self.assertEqual(proc.returncode, 0, proc.stderr)
        aa_el0 = set(_parse_tsv(proc.stdout, "source"))
        self.assertIn("selftest/fixtures/aarch64_user_task.S", aa_el0)
        self.assertIn("selftest/fixtures/aarch64_el0.S", aa_el0)
        self.assertIn("selftest/fixtures/aarch64_user_svc_uaccess.S", aa_el0)
        self.assertIn("selftest/fixtures/aarch64_user_vm.S", aa_el0)
        self.assertIn("selftest/fixtures/aarch64_user_fork_cow.S", aa_el0)
        self.assertIn("selftest/fixtures/aarch64_user_waitpid.S", aa_el0)
        self.assertIn("selftest/fixtures/aarch64_exit_retire.S", aa_el0)
        self.assertIn("selftest/fixtures/aarch64_user_exec.S", aa_el0)
        self.assertIn("selftest/fixtures/aarch64_user_signal.S", aa_el0)
        self.assertNotIn("selftest/fixtures/aarch64_user_runtime.S", aa_el0)
        self.assertNotIn("selftest/fixtures/aarch64_user_migration.S", aa_el0)

        # aarch64 runtime SMP includes aarch64_user_runtime.S
        proc = _query_make(
            "print-debt-kernel-sources",
            profile="aarch64-clang",
            extra_args=["KERNEL_SELFTEST=1", "AARCH64_USER_RUNTIME_TEST=smp"],
        )
        self.assertEqual(proc.returncode, 0, proc.stderr)
        aa_smp = set(_parse_tsv(proc.stdout, "source"))
        self.assertIn("selftest/fixtures/aarch64_user_runtime.S", aa_smp)
        self.assertNotIn("selftest/fixtures/aarch64_user_migration.S", aa_smp)
        self.assertNotIn("selftest/fixtures/aarch64_user_task.S", aa_smp)

        # aarch64 runtime migration includes aarch64_user_migration.S
        proc = _query_make(
            "print-debt-kernel-sources",
            profile="aarch64-clang",
            extra_args=["KERNEL_SELFTEST=1", "AARCH64_USER_RUNTIME_TEST=migration"],
        )
        self.assertEqual(proc.returncode, 0, proc.stderr)
        aa_mig = set(_parse_tsv(proc.stdout, "source"))
        self.assertIn("selftest/fixtures/aarch64_user_migration.S", aa_mig)
        self.assertNotIn("selftest/fixtures/aarch64_user_runtime.S", aa_mig)

    def test_probe_ignores_outer_make_flags(self) -> None:
        from tools.debt_probes import run_make_probe

        dirty_env = {
            **os.environ,
            "MAKEFLAGS": "-j99 --debug=b",
            "MAKEOVERRIDES": "KERNEL_SELFTEST=1 OS01_SYSTEST=1",
            "PROFILE": "aarch64-clang",
            "KERNEL_SELFTEST": "1",
            "OS01_SYSTEST": "1",
            "INITTAB_FILE": "config/inittab.dummy-override",
        }
        clean_x86 = run_make_probe(
            ROOT,
            probe_id="x86-default-img",
            kind="image",
            profile="x86_64-clang",
            args=["IMAGE_SET=base"],
            env={},
        )
        dirty_x86 = run_make_probe(
            ROOT,
            probe_id="x86-default-img",
            kind="image",
            profile="x86_64-clang",
            args=["IMAGE_SET=base"],
            env=dirty_env,
        )
        self.assertEqual(clean_x86.status, "ok", clean_x86.detail)
        self.assertEqual(dirty_x86.status, "ok", dirty_x86.detail)
        self.assertEqual(clean_x86.inputs, dirty_x86.inputs)

        clean_aa = run_make_probe(
            ROOT,
            probe_id="aa-selftest-img",
            kind="image",
            profile="aarch64-clang",
            args=["KERNEL_SELFTEST=1"],
            env={},
        )
        dirty_aa = run_make_probe(
            ROOT,
            probe_id="aa-selftest-img",
            kind="image",
            profile="aarch64-clang",
            args=["KERNEL_SELFTEST=1"],
            env=dirty_env,
        )
        self.assertEqual(clean_aa.status, "ok", clean_aa.detail)
        self.assertEqual(dirty_aa.status, "ok", dirty_aa.detail)
        self.assertEqual(clean_aa.inputs, dirty_aa.inputs)


class DebtProbeErrorHandlingTests(unittest.TestCase):
    def test_fake_make_failures_become_error(self) -> None:
        from tools.debt_probes import run_make_probe

        def fake_timeout(*_a, **_kw):
            raise subprocess.TimeoutExpired(cmd="make", timeout=1)

        def fake_nonzero(*_a, **_kw):
            return subprocess.CompletedProcess(args=["make"], returncode=2, stdout="", stderr="boom")

        def fake_empty(*_a, **_kw):
            return subprocess.CompletedProcess(args=["make"], returncode=0, stdout="\n  \n", stderr="")

        def fake_bad_tsv(*_a, **_kw):
            return subprocess.CompletedProcess(args=["make"], returncode=0, stdout="bogus line\n", stderr="")

        for label, runner in (
            ("timeout", fake_timeout),
            ("nonzero", fake_nonzero),
            ("empty", fake_empty),
            ("bad_tsv", fake_bad_tsv),
        ):
            with self.subTest(label=label):
                res = run_make_probe(
                    ROOT,
                    probe_id=f"fake-{label}",
                    kind="image",
                    profile="x86_64-clang",
                    args=[],
                    runner=runner,
                )
                self.assertEqual(res.status, "error", res)
                self.assertTrue(res.detail)

    def test_resolution_runner_template(self) -> None:
        import qemutests.test_resolution_switcher as res_mod

        cfg = json.loads((ROOT / "config" / "debt-probes.json").read_text(encoding="utf-8"))
        entries = [
            c
            for c in cfg.get("direct_consumers", [])
            if c.get("consumer") == "qemutests/test_resolution_switcher.py"
        ]
        self.assertEqual(len(entries), 1, entries)
        expected_template = entries[0]["inputs"][0]

        captured_cmds: list[list[str]] = []

        def fake_run(cmd, **_kwargs):
            captured_cmds.append(list(cmd))
            return subprocess.CompletedProcess(args=cmd, returncode=0, stdout="", stderr="")

        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "src.img"
            dst = Path(tmp) / "dst.img"
            src.write_bytes(b"\x00" * 4096)
            with (
                mock.patch.object(res_mod, "parse_gpt_rootfs_offset", return_value=(0, 4096)),
                mock.patch.object(res_mod.subprocess, "run", side_effect=fake_run),
            ):
                res_mod.prepare_raw_inittab_image(src, dst)

        write_cmds = [c for c in captured_cmds if any("write " in part for part in c)]
        self.assertEqual(len(write_cmds), 1, captured_cmds)
        cmd_str = " ".join(write_cmds[0])
        self.assertIn(str(ROOT / expected_template), cmd_str)

    def test_kernel_optional_variants_registered(self) -> None:
        from tools.debt_probes import run_make_probe

        checks = [
            ("x86_64-clang", ["OS01_PCI_MSI_SELFTEST=1"], "kernel/bus/pci/msi_selftest.c"),
            ("aarch64-clang", ["OS01_PCI_MSI_SELFTEST=1"], "kernel/bus/pci/msi_selftest.c"),
            ("x86_64-clang", ["FB_RESOLUTION_TEST=1"], "kernel/driver/fb_test.c"),
            ("x86_64-clang", ["CAPACITY_TEST=1"], "kernel/selftest/arch10_capacity_fixture.c"),
            ("x86_64-clang", ["X86_BOOT_IRQ_TIME_TEST=force-rtc"], "kernel/selftest/boot_irq_time_fixture.c"),
        ]
        for profile, args, expected in checks:
            with self.subTest(profile=profile, args=args):
                res = run_make_probe(
                    ROOT,
                    probe_id=f"check-{profile}-{'-'.join(args)}",
                    kind="kernel",
                    profile=profile,
                    args=args,
                )
                self.assertEqual(res.status, "ok", res.detail)
                self.assertIn(expected, res.inputs)

    def test_reference_probe_and_missing_manifest(self) -> None:
        from tools.debt_probes import run_reference_probe

        rt = run_reference_probe(
            ROOT,
            {
                "id": "refs:runtime",
                "kind": "runtime",
                "scope_dir": "runtime",
                "manifests": [
                    "runtime/Makefile",
                    "user/Makefile",
                    "mk/components/user.mk",
                    "hosttests/mk/framework.mk",
                    "config/test-catalog.json",
                ],
            },
        )
        self.assertEqual(rt.status, "ok", rt.detail)
        self.assertIn("runtime/builtins/udivti3.c", rt.inputs)

        bad = run_reference_probe(
            ROOT,
            {
                "id": "refs:missing",
                "kind": "hosttests",
                "scope_dir": "hosttests",
                "manifests": ["does/not/exist/*.mk"],
            },
        )
        self.assertEqual(bad.status, "error", bad)
        self.assertIn("does/not/exist", bad.detail)

    def test_expanded_make_probes_smoke(self) -> None:
        from tools.debt_probes import run_make_probe

        for kind, profile, expected in (
            ("boot", "x86_64-clang", "boot/uefi/main.c"),
            ("boot", "aarch64-clang", "boot/uefi/arch/aarch64/handoff.S"),
            ("libc", "x86_64-clang", "libc/stdlib/malloc.c"),
            ("user", "x86_64-clang", "user/ospkg/main.c"),
        ):
            with self.subTest(kind=kind, profile=profile):
                res = run_make_probe(
                    ROOT,
                    probe_id=f"{kind}:{profile}:smoke",
                    kind=kind,
                    profile=profile,
                    args=[],
                )
                self.assertEqual(res.status, "ok", res.detail)
                self.assertIn(expected, res.inputs)


if __name__ == "__main__":
    unittest.main()
