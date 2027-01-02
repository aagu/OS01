"""Consolidated arch10 capacity, driver model matrix, and M3/M4/M5 runner tests."""

from __future__ import annotations

TEST_MANIFEST = {
    "id": "qemutests.test_qemu_platform_runners_suite",
    "layer": "harness",
    "subsystem": "test-framework",
    "scenarios": [
        "test_framework.qemu_runners.unit"
    ],
    "tier": "pr"
}


# ==========================================================================
# Merged from qemutests/test_arch10_capacity_runner.py
# ==========================================================================

import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock


_arch10_capacity_runner__ROOT = Path(__file__).resolve().parents[1]
if str(_arch10_capacity_runner__ROOT) not in sys.path:
    sys.path.insert(0, str(_arch10_capacity_runner__ROOT))

import json
import qemutests.arch10_capacity as cap
from qemutests.harness.build_probe import make_dry_run
from qemutests.harness.proto_v2 import TestChanReader, format_v2_frame, parse_testchan_bytes


def _build_capacity_v2(cases=("poll32", "poll64", "limit", "block12", "devfs40"),
                       *, include_end: bool = True, panic: bool = False) -> bytes:
    seq = 0
    chunks: list[bytes] = []

    def emit(payload: dict) -> None:
        nonlocal seq
        chunks.append(format_v2_frame(seq, payload))
        seq += 1

    emit({"ev": "start", "id": "arch10-capacity"})
    for cid in cases:
        emit({"ev": "pass", "id": cid})
    if panic:
        emit({"ev": "panic", "msg": "fatal"})
    if include_end:
        emit({"ev": "end", "id": "arch10-capacity"})
    return b"".join(chunks)


class Arch10CapacityRunner__FakeMachineSession:
    def __init__(self, v2_bytes: bytes):
        self._v2_bytes = v2_bytes
        self.stopped = False
        self.forensics: list[str] = []

    def __call__(self, profile, *, run_dir: Path):
        self.profile = profile
        self.run_dir = Path(run_dir)
        self.testchan_log = self.run_dir / "testchan.log"
        self.reader = TestChanReader(self.testchan_log)
        return self

    def start(self) -> None:
        if self._v2_bytes:
            self.testchan_log.write_bytes(self._v2_bytes)

    def wait_for_event(self, ev_type: str, *, case_id=None, timeout: float = 30.0):
        for ev in self.reader.poll():
            p = ev.payload
            if (p.get("ev") or p.get("type")) == ev_type:
                return p
        return None

    def finish_testchan(self):
        return self.reader.finish()

    def capture_failure(self, reason: str, panic_event=None) -> dict:
        self.forensics.append(reason)
        data = {"reason": reason}
        (self.run_dir / "forensics.json").write_text(json.dumps(data))
        return data

    def stop(self) -> None:
        self.stopped = True


class TestCapacityV2Parser(unittest.TestCase):
    """Test v2 event evaluation for ARCH-10 capacity."""

    def test_valid_v2_passes(self):
        res = cap.evaluate_capacity_v2(parse_testchan_bytes(_build_capacity_v2()))
        self.assertTrue(res.passed, f"Expected PASS, got: {res.errors}")
        self.assertTrue(res.poll32_passed)
        self.assertTrue(res.poll64_passed)
        self.assertTrue(res.limit_passed)
        self.assertTrue(res.block12_passed)
        self.assertTrue(res.devfs40_passed)

    def test_missing_case_fails(self):
        all_cases = ("poll32", "poll64", "limit", "block12", "devfs40")
        for drop in all_cases:
            sub = [c for c in all_cases if c != drop]
            res = cap.evaluate_capacity_v2(parse_testchan_bytes(_build_capacity_v2(sub)))
            self.assertFalse(res.passed, f"Stream missing {drop!r} must fail")

    def test_missing_end_fails(self):
        res = cap.evaluate_capacity_v2(
            parse_testchan_bytes(_build_capacity_v2(include_end=False)),
            timed_out=True,
        )
        self.assertFalse(res.passed)

    def test_kernel_panic_fails(self):
        res = cap.evaluate_capacity_v2(parse_testchan_bytes(_build_capacity_v2(panic=True)))
        self.assertFalse(res.passed)


class TestCapacityRunner(unittest.TestCase):
    """Test MachineSession wiring, pvpanic, and normal-image isolation."""

    def test_runner_uses_machine_session_and_paths(self):
        fake = Arch10CapacityRunner__FakeMachineSession(_build_capacity_v2())
        with tempfile.TemporaryDirectory() as tmpdir:
            img = Path(tmpdir) / "test_disk.img"
            fw = Path(tmpdir) / "OVMF.fd"
            img.touch()
            fw.touch()

            res = cap.run_arch10_capacity(
                image_path=str(img),
                firmware_path=str(fw),
                smp=2,
                timeout=120,
                session_factory=fake,
            )
            self.assertTrue(res.passed)
            self.assertTrue(fake.stopped)
            self.assertEqual(fake.profile.cpus, 2)
            self.assertTrue(fake.profile.pvpanic)
            self.assertEqual(fake.profile.image, str(img.resolve()))
            self.assertEqual(fake.profile.firmware, str(fw.resolve()))

    def test_runner_preserves_normal_image(self):
        fake = Arch10CapacityRunner__FakeMachineSession(_build_capacity_v2())
        with tempfile.TemporaryDirectory() as tmpdir:
            normal_img = Path(tmpdir) / "normal_disk.img"
            test_img = Path(tmpdir) / "test_disk.img"
            fw = Path(tmpdir) / "OVMF.fd"
            normal_img.write_text("NORMAL_IMAGE_DATA")
            test_img.write_text("TEST_IMAGE_DATA")
            fw.touch()

            res = cap.run_arch10_capacity(
                image_path=str(test_img),
                firmware_path=str(fw),
                normal_image_path=str(normal_img),
                timeout=120,
                session_factory=fake,
            )
            self.assertTrue(res.passed)
            self.assertEqual(normal_img.read_text(), "NORMAL_IMAGE_DATA")


class TestCapacityDispatch(unittest.TestCase):
    """The run_test.py dispatch entry must feed the runner's resolved fields."""

    def _tester(self, image, firmware, *, smp=None, effective_smp="1",
                timeout=120):
        class _Tester:
            pass
        tester = _Tester()
        tester.disk_img = image
        tester.firmware = firmware
        tester.smp = smp
        tester._effective_smp = effective_smp
        tester.timeout = timeout
        return tester

    def test_dispatch_uses_effective_smp_and_firmware(self):
        with tempfile.TemporaryDirectory() as tmpdir:
            img = Path(tmpdir) / "test_disk.img"
            fw = Path(tmpdir) / "OVMF.fd"
            img.touch()
            fw.touch()
            tester = self._tester(str(img), str(fw), smp=None,
                                  effective_smp="2", timeout=77)
            passed = cap.CapacityResult(passed=True)
            with mock.patch.object(cap, "run_arch10_capacity",
                                   return_value=passed) as run:
                self.assertTrue(cap.test_arch10_capacity(tester))
            kwargs = run.call_args.kwargs
            self.assertEqual(kwargs["image_path"], str(img))
            self.assertEqual(kwargs["firmware_path"], str(fw))
            self.assertEqual(kwargs["smp"], 2)
            self.assertEqual(kwargs["timeout"], 77)

    def test_dispatch_prefers_explicit_smp(self):
        tester = self._tester("img", "fw", smp=3, effective_smp="2")
        passed = cap.CapacityResult(passed=True)
        with mock.patch.object(cap, "run_arch10_capacity",
                               return_value=passed) as run:
            self.assertTrue(cap.test_arch10_capacity(tester))
        self.assertEqual(run.call_args.kwargs["smp"], 3)

    def test_dispatch_requires_firmware(self):
        tester = self._tester("img", None, effective_smp="1")
        with mock.patch.object(cap, "run_arch10_capacity") as run:
            self.assertFalse(cap.test_arch10_capacity(tester))
        run.assert_not_called()


class TestBuildVariantIsolation(unittest.TestCase):
    """Test build variant rejection and directory isolation."""

    def test_non_0_1_switch_rejected(self):
        cmd = ["make", "--no-print-directory", "-n", "CAPACITY_TEST=2", "kernel.bin"]
        p = subprocess.run(cmd, cwd=str(_arch10_capacity_runner__ROOT), capture_output=True, text=True, timeout=60)
        self.assertNotEqual(p.returncode, 0, "CAPACITY_TEST=2 must be rejected at parse time")
        self.assertIn("must be 0 or 1", p.stderr + p.stdout)

    def test_aarch64_profile_rejected(self):
        cmd = [
            "make", "--no-print-directory", "-n",
            "PROFILE=aarch64-clang", "CAPACITY_TEST=1",
            "kernel.bin"
        ]
        p = subprocess.run(cmd, cwd=str(_arch10_capacity_runner__ROOT), capture_output=True, text=True, timeout=60)
        self.assertNotEqual(p.returncode, 0, "CAPACITY_TEST=1 must be rejected on aarch64 profile")
        self.assertTrue(any(phrase in (p.stderr + p.stdout).lower() for phrase in ["x86-only", "only supported on x86"]))

    def test_conflicting_variants_rejected(self):
        conflicts = [
            "OS01_SYSTEST=1",
            "KERNEL_SELFTEST=1",
            "OS01_NETTEST=1",
            "KERNEL_CANARY_SELFTEST=1",
            "FB_RESOLUTION_TEST=1",
            "DRIVER_MODEL_FAULT=bad-nic-bar",
        ]
        for c in conflicts:
            cmd = [
                "make", "--no-print-directory", "-n",
                "CAPACITY_TEST=1", c, "kernel.bin"
            ]
            p = subprocess.run(cmd, cwd=str(_arch10_capacity_runner__ROOT), capture_output=True, text=True, timeout=60)
            self.assertNotEqual(p.returncode, 0, f"CAPACITY_TEST=1 + {c} must fail at parse time")

    def test_submake_allowed_contains_flag(self):
        project_mk = (_arch10_capacity_runner__ROOT / "mk" / "project.mk").read_text()
        self.assertIn("CAPACITY_TEST", project_mk)

    def test_variant_directories_isolated(self):
        paths = cap.arch10_capacity_variant_paths(_arch10_capacity_runner__ROOT, "x86_64-clang")
        self.assertIn("arch10-capacity", str(paths["kernel_build"]))
        self.assertIn("arch10-capacity", str(paths["user_build"]))
        self.assertIn("arch10-capacity", str(paths["image_dir"]))
        self.assertIn("arch10-capacity", str(paths["disk_img"]))

        # The capacity fixture only enters the CAPACITY_TEST object list:
        # the normal kernel build must not compile it at all.  The check
        # reads the build graph, not the text of kernel/Makefile.
        normal = make_dry_run(_arch10_capacity_runner__ROOT, "-B", "kernel.bin",
                              extra=["PROFILE=x86_64-clang"])
        variant = make_dry_run(_arch10_capacity_runner__ROOT, "-B", "kernel.bin",
                               extra=["PROFILE=x86_64-clang", "CAPACITY_TEST=1"])
        # A bare tree makes the root kernel.bin recipe skip the kernel
        # sub-make outright (it needs the runtime receipt and libk.a a
        # real build produces), so the dry run never reaches the object
        # list this probe reads.  The framework regression job runs with
        # no build prerequisites by design; test_boot_lifecycle already
        # skips for the same missing-build reason.
        #
        # Match the guard's echo as an executed output line: GNU make
        # runs recipe lines that contain ``make`` even under ``-n``, so
        # the skip really is echoed, while the same text also appears
        # inside the *printed* recipe body (``echo "  [dry-run] ...``)
        # in every tree.  Anchoring at line start separates the two.
        if re.search(r"^[ \t]*\[dry-run\] kernel\.bin: skipped",
                     variant, re.MULTILINE):
            self.skipTest(
                "bare tree: the kernel.bin dry run cannot reach the object list")
        self.assertNotIn("arch10_capacity_fixture", normal,
                         "the normal build must not compile the capacity fixture")
        self.assertIn("arch10_capacity_fixture", variant,
                      "the CAPACITY_TEST build must compile the capacity fixture")



class TestCapacityGuestFdLimitContract(unittest.TestCase):
    """Guest test_limits must account for already-open descriptors.

    The MachineSession v2 migration opens /dev/testchan at startup; that
    descriptor occupies fd 3, so lowering RLIMIT_NOFILE to 4 and assuming
    fd 3 is free made the guest exit with EMFILE before emitting the limit
    payload (CI run 50451201561).
    """

    def test_limits_probe_accounts_for_open_testchan_fd(self):
        compiler = shutil.which("clang") or shutil.which("cc")
        if not compiler:
            self.skipTest("no host C compiler available")
        guest_src = _arch10_capacity_runner__ROOT / "user" / "test_arch10_capacity" / "test_arch10_capacity.c"
        with tempfile.TemporaryDirectory(prefix="arch10-limit-probe-") as td:
            wrapper = Path(td) / "probe.c"
            binary = Path(td) / "probe"
            wrapper.write_text(
                "#define main guest_capacity_main\n"
                f'#include "{guest_src}"\n'
                "#undef main\n"
                "\n"
                "int main(void) {\n"
                "    struct rlimit lim = { .rlim_cur = 64, .rlim_max = 64 };\n"
                "    if (setrlimit(RLIMIT_NOFILE, &lim) != 0) return 77;\n"
                "    /* Simulate the v2 harness holding /dev/testchan open. */\n"
                '    g_tc_fd = open("/dev/null", O_WRONLY | O_CLOEXEC);\n'
                "    if (g_tc_fd < 0) return 78;\n"
                "    test_limits();\n"
                "    return 0;\n"
                "}\n"
            )
            p = subprocess.run(
                [compiler, "-std=gnu11", str(wrapper), "-o", str(binary)],
                capture_output=True, text=True, timeout=60)
            self.assertEqual(
                p.returncode, 0,
                f"host compile failed:\n{p.stdout}\n{p.stderr}")
            r = subprocess.run(
                [str(binary)], capture_output=True, text=True, timeout=30)
            self.assertEqual(
                r.returncode, 0,
                f"guest test_limits failed with fd 3 occupied:\n"
                f"{r.stdout}\n{r.stderr}")
            self.assertIn("[arch10-capacity] limit PASS", r.stdout)


# ==========================================================================
# Merged from qemutests/test_driver_model_matrix.py
# ==========================================================================

import os
import re
import sys
import unittest


# Test target directory
HERE = os.path.dirname(os.path.abspath(__file__))
WORKTREE_ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

import driver_model_matrix as DMM  # noqa: E402


class TestObserverCaseMapping(unittest.TestCase):
    """unsupported/modern-only MUST map to 'observe'; the 'none' fault
    must produce no observation counters (it is the canonical, uninjected
    build)."""

    def test_observer_case_mapping(self):
        for case in ("unsupported", "modern-only"):
            fault = DMM.case_fault(case)
            self.assertEqual(
                fault, "observe",
                f"case {case!r} must map to fault 'observe', got {fault!r}",
            )

    def test_none_fault_produces_zero_counts(self):
        plan = DMM.build_matrix_plan(smp=1, fault="none")
        # No test_fault.c is compiled in for none → observation counters
        # must be 0 / disabled in the kernel build.
        self.assertFalse(plan["observability"]["enabled"],
                         "fault=none must not enable observation counters")


class TestFaultVariantPathsAndCombinations(unittest.TestCase):
    """Each non-none fault resolves to a unique set of build paths under
    build/<profile>/{kernel,artifacts/kernel,image}/driver-model-<fault>/.
    Unknown faults are rejected; conflicting kernel flags abort the build
    at parse time.  Real Make dry-runs verify the actual paths."""

    FAULTS_VALID = ("none", "observe", "bad-nic-bar",
                    "adapter-fail", "ahci-empty", "irq-conflict")

    def test_valid_faults_have_paths(self):
        for fault in self.FAULTS_VALID:
            plan = DMM.fault_variant_paths(fault)
            for k in ("kernel_build", "kernel_artifact", "image_dir",
                       "manifest", "disk_img"):
                self.assertIn(k, plan, f"fault {fault!r} missing path {k!r}")
                p = str(plan[k])
                if fault == "none":
                    # Canonical build: no fault slug in any path.
                    self.assertNotIn("driver-model-", p,
                                     f"{k} unexpectedly contains slug: {p}")
                else:
                    self.assertIn(f"driver-model-{fault}", p,
                                  f"path {k!r} missing fault slug: {p!r}")

    def test_unknown_fault_rejected(self):
        with self.assertRaises(ValueError):
            DMM.fault_variant_paths("not-a-fault")

    def test_conflicting_kernel_flag_rejected_at_parse(self):
        # Non-none + any of KERNEL_SELFTEST / OS01_SYSTEST / OS01_NETTEST
        # / KERNEL_CANARY_SELFTEST / KERNEL_TEST_FORCE_NO_RNDRRS must be
        # rejected before any recipe runs.  We invoke make -n and expect
        # a non-zero exit + an error message naming the conflict.
        for conflict in (
            "KERNEL_SELFTEST=1",
            "OS01_SYSTEST=1",
            "OS01_NETTEST=1",
            "KERNEL_CANARY_SELFTEST=1",
            "KERNEL_TEST_FORCE_NO_RNDRRS=1",
        ):
            rc, out = DMM.dry_run_kernel_build(
                fault="bad-nic-bar", extra=(conflict,)
            )
            self.assertNotEqual(rc, 0,
                                f"conflict {conflict} must abort (rc=0)")
            self.assertRegex(out, r"(?i)(cannot|conflict|not.*combined|invalid)")


class TestMatrixCoverage(unittest.TestCase):
    """The 15 named cases must all be present in the matrix."""

    EXPECTED = (
        "all", "e1000", "virtio", "mixed", "two-e1000", "two-virtio",
        "no-nic", "no-ahci", "empty-ahci", "poll-busy", "bad-nic",
        "adapter-fail", "unsupported", "modern-only", "net-block-smp",
    )

    def test_all_cases(self):
        names = DMM.matrix_case_names()
        for c in self.EXPECTED:
            self.assertIn(c, names, f"matrix missing case {c!r}")

    def test_matrix_covers_unsupported_and_block_stress(self):
        names = set(DMM.matrix_case_names())
        # The brief explicitly calls these out as required.
        for c in ("unsupported", "modern-only", "net-block-smp"):
            self.assertIn(c, names, f"matrix missing case {c!r}")

    def test_net_block_smp_is_smp2_only(self):
        """net-block-smp is fixed SMP=2 per its brief; the runner
        must filter out other SMP values.  Every other case must
        support SMP=1 AND SMP=2."""
        c = DMM.case_dict("net-block-smp")
        self.assertEqual(c["smp"], (2,),
                         f"net-block-smp must be SMP=2-only, got {c['smp']}")
        # No other case should be SMP-restricted the same way.
        for name in DMM.matrix_case_names():
            if name == "net-block-smp":
                continue
            d = DMM.case_dict(name)
            self.assertIn(1, d["smp"],
                          f"case {name!r} must support SMP=1")
            self.assertIn(2, d["smp"],
                          f"case {name!r} must support SMP=2")

    def test_unsupported_uses_per_bdf_assertions(self):
        """unsupported must assert per-BDF counters on BOTH the
        unmatched device (e1000e 8086:10d3) and the matched device
        (e1000 8086:100e).  Aggregate-only assertions can't tell
        them apart."""
        c = DMM.case_dict("unsupported")
        assertions = c.get("observation_assertions", {})
        # Per-BDF keys use bdf[<vendor>:<device>].<counter> form.
        self.assertIn("bdf[8086:10d3].probe_calls", assertions,
                      "unsupported must assert e1000e probe == 0")
        self.assertIn("bdf[8086:10d3].bar_writes", assertions,
                      "unsupported must assert e1000e bar_writes == 0")
        self.assertIn("bdf[8086:100e].adapter_registrations", assertions,
                      "unsupported must assert e1000 adapter_registrations >= 1")

    def test_modern_only_is_a_positive_case(self):
        """modern-only drives a modern-only virtio-net device (1af4:1041).

        The Modern virtio-net-pci driver binds it, so the case expects
        the card and a traffic probe.  The "0x1041 stays UNBOUND" rule
        only held while the OS01 virtio-net driver was legacy-only; the
        unmatched-device coverage lives in the "unsupported" case."""
        c = DMM.case_dict("modern-only")
        self.assertEqual(c.get("probe"), "udp 10.0.2.2 10001")
        self.assertEqual(tuple(c.get("expected_cards", ())), ("eth0",))
        self.assertNotIn(
            "observation_assertions", c,
            "modern-only must not assert the unmatched-device counters")


class TestPerBdfObservationParsing(unittest.TestCase):
    """parse_observation_dump must expose per-BDF counters under
    the bdf[<vendor>:<device>] namespace so matrix cases can assert
    per-device counters without hard-coding the BDF."""

    SAMPLE_LOG = (
        "arch9-fault: active=1 drivers=3 probe=2 unbound_no_match=1 "
        "unbound_after_id=1 bar_writes=1 adapters=1 publishes=1 "
        "ahci_ports=1\n"
        "arch9-fault-dev: bdf=0000:00:01.0 vendor=8086 device=100e "
        "probe=1 bar=0 adapter=1 unbound_no_match=0\n"
        "arch9-fault-dev: bdf=0000:00:02.0 vendor=8086 device=10d3 "
        "probe=0 bar=0 adapter=0 unbound_no_match=1\n"
    )

    def test_aggregate_counters_still_present(self):
        counters = DMM.parse_observation_dump(self.SAMPLE_LOG)
        self.assertEqual(counters.get("probe_calls"), 2)
        self.assertEqual(counters.get("bar_writes"), 1)
        self.assertEqual(counters.get("adapter_registrations"), 1)

    def test_per_bdf_counters_by_vendor_device(self):
        counters = DMM.parse_observation_dump(self.SAMPLE_LOG)
        # e1000 (matched) has 1 probe and 1 adapter registration.
        self.assertEqual(counters.get("bdf[8086:100e].probe_calls"), 1)
        self.assertEqual(counters.get("bdf[8086:100e].adapter_registrations"), 1)
        # e1000e (unmatched) has 0 probes and 0 BAR writes.
        self.assertEqual(counters.get("bdf[8086:10d3].probe_calls"), 0)
        self.assertEqual(counters.get("bdf[8086:10d3].bar_writes"), 0)

    def test_per_bdf_counters_by_full_bdf(self):
        counters = DMM.parse_observation_dump(self.SAMPLE_LOG)
        # Full-BDF lookup also works for debug / forensic use.
        self.assertEqual(counters.get("bdf.0000:00:01.0.adapter_registrations"), 1)
        self.assertEqual(counters.get("bdf.0000:00:02.0.probe_calls"), 0)


class TestNoNicArgv(unittest.TestCase):
    """no-nic case must omit the default NIC; -nic none is required."""

    def test_no_nic_argv(self):
        argv = DMM.build_mock_qemu_argv(case="no-nic", smp=1)
        self.assertIn("-nic", argv)
        # QEMU's -nic takes a model argument. The brief pins "-nic none"
        # so a missing default NIC is unambiguous; verify the literal.
        nic_arg = argv[argv.index("-nic") + 1]
        self.assertEqual(nic_arg, "none",
                         f"no-nic must use '-nic none', got {nic_arg!r}")


class TestDualNetdevSeparateSubnets(unittest.TestCase):
    """two-e1000 / two-virtio must use two netdevs, two MAC addresses,
    and two distinct subnets (10.0.2.0/24 + 10.0.3.0/24)."""

    def test_dual_netdev_separate_subnets(self):
        for case in ("two-e1000", "two-virtio"):
            argv = DMM.build_mock_qemu_argv(case=case, smp=1)
            # Count actual user-mode netdev occurrences (-netdev user,...)
            user_netdevs = [argv[i+1] for i, a in enumerate(argv)
                            if a == "-netdev" and argv[i+1].startswith("user")]
            self.assertEqual(len(user_netdevs), 2,
                             f"{case}: expected 2 -netdev user, "
                             f"got {len(user_netdevs)}")
            self.assertTrue(any("10.0.2." in n for n in user_netdevs),
                            f"{case}: missing 10.0.2.0/24 netdev")
            self.assertTrue(any("10.0.3." in n for n in user_netdevs),
                            f"{case}: missing 10.0.3.0/24 netdev")
            # Two -device entries (one per NIC) — accept both "e1000"
            # and "e1000,netdev=net0" since either form is legal QEMU
            # argv; the harness only cares that the NIC tokens appear.
            devices = [argv[i+1] for i, a in enumerate(argv) if a == "-device"]
            nic_devices = [d for d in devices
                           if d == "e1000"
                           or d.startswith("e1000,")
                           or d == "virtio-net-pci"
                           or d.startswith("virtio-net-pci,")]
            self.assertEqual(len(nic_devices), 2,
                             f"{case}: expected 2 NIC devices")


class TestBootFailureIsNotPass(unittest.TestCase):
    """A QEMU run that never reaches the kernel marker (or fails to
    handoff from UEFI) is NOT a PASS — even if its log contains
    'PASS' substrings. The harness MUST require the boot marker."""

    def test_boot_failure_is_not_pass(self):
        fake_log = (
            "UEFI firmware banner\n"
            "random junk\n"
            "PASS: this is just a substring\n"
            "[no kernel handoff, no percpu, no init]\n"
        )
        # boot_marker must be checked before any PASS interpretation.
        with self.assertRaises(DMM.BootMarkerMissing):
            DMM.assert_boot_completed(fake_log, timeout=5)


class TestEachCardEvidenceRequired(unittest.TestCase):
    """A two-card case with only eth0 success is rejected — both cards
    must produce netmodeltest evidence."""

    def test_each_card_evidence_required(self):
        # The grep pattern requires iface=ethX on its own line. Use a
        # bare 'iface=eth1' line to force the rejection.
        fake_log = (
            "[netmodeltest] iface=eth0 ip=10.0.2.15 PASS\n"
            # No iface=eth1 line at all.
            "[netmodeltest] overall RESULT: FAIL\n"
        )
        with self.assertRaises(DMM.CardEvidenceMissing):
            DMM.assert_each_card_has_evidence(
                fake_log, expected_cards=("eth0", "eth1"))


class TestProbeAndSocketDeadlines(unittest.TestCase):
    """socket() on a non-ONLINE stack must return -ENETDOWN within 2
    seconds. The harness must enforce this deadline."""

    def test_probe_marker_missing_fails(self):
        # A no-nic run that never emits the netmodeltest probe marker
        # (e.g., kernel panic before userland) is a fail.
        fake_log = "no markers here\n"
        with self.assertRaises(DMM.ProbeMarkerMissing):
            DMM.assert_probe_marker_present(fake_log, case="no-nic")

    def test_socket_deadline_two_seconds(self):
        # If a no-nic case takes >2s from the probe-marker line to the
        # socket() outcome, the harness must reject.
        # A log with a 5-second gap (e.g., a hung socket call) is FAIL.
        fake_log = """
[netmodeltest] BEGIN no-nic @ t=100.0
[netmodeltest] PROBE_BEGIN @ t=100.1
[netmodeltest] socket() returned rc=-101 errno=ENETDOWN @ t=105.5
"""
        with self.assertRaises(DMM.SocketDeadlineExceeded):
            DMM.assert_socket_deadline(fake_log, deadline_s=2.0)


class TestIrqModeAssertion(unittest.TestCase):
    """ARCH-9 whole-branch final review: matrix's irq-conflict case
    must verify the second card's POLL fallback.  The kernel emits
    `arch9-irq-mode: bdf=0000:00:01.0 nic=eth0 mode=INTX` lines
    (under OS01_TEST_FAULT) and the harness greps them."""

    def test_irq_conflict_asserts_poll_for_second_card(self):
        # A log containing BOTH nic=eth0 (INTX) AND nic=eth1 (POLL)
        # must satisfy the irq-conflict matrix contract.
        fake_log = (
            "[netmodeltest] iface=eth0 ip=10.0.2.15 PASS\n"
            "arch9-irq-mode: bdf=0000:00:02.0 nic=eth0 mode=INTX\n"
            "[netmodeltest] iface=eth1 ip=10.0.3.15 PASS\n"
            "arch9-irq-mode: bdf=0000:00:03.0 nic=eth1 mode=POLL\n"
        )
        # No exception raised — contract satisfied.
        DMM.assert_irq_mode(
            fake_log, nic_modes=(("eth0", "INTX"), ("eth1", "POLL")))

    def test_irq_mode_missing_line_raises(self):
        # The second-card POLL marker is absent → FAIL.
        fake_log = (
            "arch9-irq-mode: bdf=0000:00:02.0 nic=eth0 mode=INTX\n"
            "[netmodeltest] iface=eth1 ip=10.0.3.15 PASS\n"
            # No arch9-irq-mode for eth1
        )
        with self.assertRaises(DMM.IrqModeAssertionFailed):
            DMM.assert_irq_mode(
                fake_log, nic_modes=(("eth0", "INTX"), ("eth1", "POLL")))

    def test_irq_mode_wrong_mode_raises(self):
        # Both lines present, but eth1 is INTX (the fault didn't fire)
        # — the matrix must REJECT this: it would silently pass on
        # a topology where both NICs got IRQs and the second card's
        # POLL fallback never happened.
        fake_log = (
            "arch9-irq-mode: bdf=0000:00:02.0 nic=eth0 mode=INTX\n"
            "arch9-irq-mode: bdf=0000:00:03.0 nic=eth1 mode=INTX\n"
        )
        with self.assertRaises(DMM.IrqModeAssertionFailed):
            DMM.assert_irq_mode(
                fake_log, nic_modes=(("eth0", "INTX"), ("eth1", "POLL")))

    def test_irq_conflict_case_declares_mode_assertion(self):
        """The irq-conflict case MUST declare a mode_assertion so the
        per-card POLL fallback is enforced at the matrix runner, not
        just optional in production."""
        c = DMM.case_dict("irq-conflict")
        ma = c.get("mode_assertion", ())
        self.assertTrue(len(ma) >= 2,
                        "irq-conflict must declare per-NIC mode_assertion")
        # The contract pins eth0 == INTX AND eth1 == POLL.
        as_dict = dict(ma)
        self.assertEqual(as_dict.get("eth0"), "INTX",
                         "irq-conflict eth0 must be INTX")
        self.assertEqual(as_dict.get("eth1"), "POLL",
                         "irq-conflict eth1 must be POLL")

    def test_other_cases_have_no_mode_assertion(self):
        """Only irq-conflict declares mode_assertion; other cases are
        silent on per-NIC IRQ mode.  The production build never emits
        the line, so a non-fault case declaring mode_assertion would
        fail spuriously."""
        for case in DMM.matrix_case_names():
            if case == "irq-conflict":
                continue
            c = DMM.case_dict(case)
            self.assertNotIn("mode_assertion", c,
                              f"{case}: must not declare mode_assertion")


class TestVariantHashProtection(unittest.TestCase):
    """A fault fixture must NOT pollute the normal image.  The harness
    records sha256 before/after a fault build and rejects any drift."""

    def test_variant_hash_protection(self):
        before = "abcd" * 16
        # After the fixture builds, the normal image hash is unchanged.
        ok = DMM.assert_normal_image_hash_unchanged(
            before_sha256=before, after_sha256=before)
        self.assertTrue(ok)

        # If the fixture DID pollute, the harness raises.
        with self.assertRaises(DMM.NormalImagePolluted):
            DMM.assert_normal_image_hash_unchanged(
                before_sha256=before,
                after_sha256="1234" * 16,
            )


class TestMatrixSnapshotRequired(unittest.TestCase):
    """Every case's launch argv must contain -snapshot.  Missing
    -snapshot MUST be rejected before QEMU starts so a real disk
    image is never written to."""

    def test_matrix_snapshot_required(self):
        for case in DMM.matrix_case_names():
            argv = DMM.build_mock_qemu_argv(case=case, smp=1)
            self.assertIn("-snapshot", argv,
                          f"case {case!r}: -snapshot missing from argv")


# ==========================================================================
# Merged from qemutests/test_m3_runners.py
# ==========================================================================

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace

from qemutests import (
    aarch64_acpi_e2e,
    fb_pixel_verify,
    usb_hotplug_e2e,
    x86_64_acpi_e2e,
)
from qemutests.harness.machine import MachineSession
from qemutests.harness.qmp import QmpError

_m3_runners__ROOT = Path(__file__).resolve().parents[1]



class _FakeQmp:
    def __init__(self, fail_exc: Exception | None = None) -> None:
        self.commands: list[tuple[str, dict | None]] = []
        self._fail_exc = fail_exc

    def execute(self, command: str, arguments: dict | None = None):
        self.commands.append((command, arguments))
        if self._fail_exc is not None:
            raise self._fail_exc
        return {}

    def cmd(self, name: str, args: dict | None = None):
        return self.execute(name, args)

    def quit(self) -> None:
        self.commands.append(("quit", None))


class M3Runners__FakeMachineSession:
    def __init__(self, profile, run_dir=None, *, timeout_s=None,
                 initial_text="", on_send=None, on_qmp=None) -> None:
        self.profile = profile
        self.run_dir = Path(run_dir) if run_dir else Path(tempfile.mkdtemp())
        self.testchan_log = self.run_dir / "testchan.log"
        self.serial_log = self.run_dir / "serial.log"
        self.argv = MachineSession(profile, run_dir=self.run_dir).build_command()
        self.text = initial_text
        self.returncode = None
        self.stopped_by_runner = False
        self.proc = None
        self.sent: list[bytes] = []
        self._on_send = on_send
        self.qmp = _FakeQmp()
        if on_qmp is not None:
            orig_exec = self.qmp.execute
            def _hook(command, arguments=None):
                res = orig_exec(command, arguments)
                on_qmp(self, command, arguments)
                return res
            self.qmp.execute = _hook

    def build_command(self) -> list[str]:
        return list(self.argv)

    def start(self) -> None:
        pass

    def send(self, data: bytes) -> None:
        self.sent.append(data)
        if self._on_send is not None:
            self._on_send(self, data)

    def wait_exit(self, timeout: float = 5.0) -> int | None:
        return self.returncode

    def stop(self) -> None:
        if self.returncode is None:
            self.stopped_by_runner = True
            self.returncode = 0

    def close(self) -> None:
        pass


class M3RunnerMigrationTests(unittest.TestCase):
    def test_help_parses_for_all_m3_runners(self) -> None:
        for script in (
            "qemutests/x86_64_acpi_e2e.py",
            "qemutests/aarch64_acpi_e2e.py",
            "qemutests/usb_hotplug_e2e.py",
            "qemutests/fb_pixel_verify.py",
            "qemutests/aarch64_lma_layout.py",
        ):
            proc = subprocess.run(
                [sys.executable, script, "--help"],
                cwd=str(_m3_runners__ROOT), capture_output=True, text=True, timeout=30,
            )
            self.assertEqual(proc.returncode, 0, f"{script} --help failed:\n{proc.stderr}")

    def test_x86_acpi_power_button_uses_machine_session_and_writes_v2(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            build = Path(td) / "build"
            base_text = "\n".join(x86_64_acpi_e2e.REQUIRED_MARKERS) + "\n# \n"

            def on_qmp(sess, cmd, _args):
                if cmd == "system_powerdown":
                    sess.text += "\n".join(x86_64_acpi_e2e.POWER_BUTTON_EVENT_MARKERS) + "\n"
                    sess.returncode = 0

            orig = x86_64_acpi_e2e.MachineSession
            x86_64_acpi_e2e.MachineSession = lambda p, run_dir=None, timeout_s=None: M3Runners__FakeMachineSession(
                p, run_dir=run_dir, timeout_s=timeout_s, initial_text=base_text, on_qmp=on_qmp,
            )
            try:
                args = SimpleNamespace(
                    qemu="qemu-system-x86_64", firmware="/tmp/OVMF.fd", image="/tmp/disk.img",
                    smp=2, memory=512, timeout=5.0, poweroff=False, test_power_button=True,
                    log_file="", build_dir=str(build), profile="x86_64-clang",
                )
                rc = x86_64_acpi_e2e.run_e2e(args)
            finally:
                x86_64_acpi_e2e.MachineSession = orig

            self.assertEqual(rc, 0)
            reports = list(build.rglob("result.json"))
            self.assertEqual(len(reports), 1)
            data = json.loads(reports[0].read_text(encoding="utf-8"))
            self.assertEqual(data["schema_version"], 2)
            self.assertEqual(data["status"], "PASS")
            self.assertNotIn("-no-shutdown", data["argv"])

    def test_aarch64_acpi_profile_and_v2_report(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            fw = Path(td) / "QEMU_EFI.fd"
            fw.write_bytes(b"\x00" * 64)
            build = Path(td) / "build"
            base_text = "\n".join(aarch64_acpi_e2e.REQUIRED_MARKERS) + "\n# \n\n"
            a64_cpufreq = (
                "CPFREQ_BEGIN\n"
                "-r--r--r--    1     16576 /proc/cpufreq\n"
                "CPFREQ_MID\n"
                "Version: 1\n"
                "SampleNs: 9000\n"
                "Backend: none\n"
                "TscInvariant: na\n"
                "Arat: na\n"
                "CpuCount: 2\n"
                "cpu0:\tonline=1 state=unsupported reason=backend_unavailable "
                "source=none cpc_space=none cur_khz=0 base_khz=0 min_khz=0 "
                "max_khz=0 sampled_ns=9000\n"
                "cpu1:\tonline=1 state=unsupported reason=backend_unavailable "
                "source=none cpc_space=none cur_khz=0 base_khz=0 min_khz=0 "
                "max_khz=0 sampled_ns=9000\n"
                "CPFREQ_END\n"
            )

            def on_send(sess, data):
                if "ls -l /proc/cpufreq" in data.decode("utf-8", "replace"):
                    sess.text += a64_cpufreq

            orig = aarch64_acpi_e2e.MachineSession
            aarch64_acpi_e2e.MachineSession = lambda p, run_dir=None, timeout_s=None: M3Runners__FakeMachineSession(
                p, run_dir=run_dir, timeout_s=timeout_s, initial_text=base_text,
                on_send=on_send,
            )
            try:
                args = SimpleNamespace(
                    qemu="qemu-system-aarch64", firmware=str(fw), image="/tmp/disk.img",
                    gic_version="3", smp=2, memory=512, timeout=5, poweroff=False,
                    log_file="", build_dir=str(build), profile="aarch64-clang",
                )
                rc = aarch64_acpi_e2e.run_e2e(args)
            finally:
                aarch64_acpi_e2e.MachineSession = orig

            self.assertEqual(rc, 0)
            reports = list(build.rglob("result.json"))
            self.assertEqual(len(reports), 1)
            data = json.loads(reports[0].read_text(encoding="utf-8"))
            self.assertEqual(data["schema_version"], 2)
            self.assertEqual(data["status"], "PASS")
            self.assertIn("virt,acpi=on,gic-version=3", data["argv"])
            self.assertNotIn("-no-shutdown", data["argv"])

    def test_aarch64_acpi_cpufreq_fail_closed_reason_enforced(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            fw = Path(td) / "QEMU_EFI.fd"
            fw.write_bytes(b"\x00" * 64)
            base_text = "\n".join(aarch64_acpi_e2e.REQUIRED_MARKERS) + "\n# \n\n"
            bad_dump = (
                "CPFREQ_BEGIN\n"
                "-r--r--r--    1     16576 /proc/cpufreq\n"
                "CPFREQ_MID\n"
                "Version: 1\n"
                "SampleNs: 9000\n"
                "Backend: none\n"
                "TscInvariant: na\n"
                "Arat: na\n"
                "CpuCount: 1\n"
                "cpu0:\tonline=1 state=unsupported reason=hypervisor "
                "source=none cpc_space=none cur_khz=0 base_khz=0 min_khz=0 "
                "max_khz=0 sampled_ns=9000\n"
                "CPFREQ_END\n"
            )

            def on_send(sess, data):
                if "ls -l /proc/cpufreq" in data.decode("utf-8", "replace"):
                    sess.text += bad_dump

            orig = aarch64_acpi_e2e.MachineSession
            aarch64_acpi_e2e.MachineSession = lambda p, run_dir=None, timeout_s=None: M3Runners__FakeMachineSession(
                p, run_dir=run_dir, timeout_s=timeout_s, initial_text=base_text,
                on_send=on_send,
            )
            try:
                args = SimpleNamespace(
                    qemu="qemu-system-aarch64", firmware=str(fw), image="/tmp/disk.img",
                    gic_version="3", smp=2, memory=512, timeout=5, poweroff=False,
                    log_file="", build_dir="", profile="aarch64-clang",
                )
                rc = aarch64_acpi_e2e.run_e2e(args)
            finally:
                aarch64_acpi_e2e.MachineSession = orig

            self.assertEqual(rc, 1)

    def test_usb_hotplug_profiles_and_shell_cmd(self) -> None:
        for arch in ("x86_64", "aarch64"):
            args = SimpleNamespace(arch=arch, qemu="", image="/tmp/disk.img", ovmf="/tmp/fw.fd")
            prof = usb_hotplug_e2e._build_profile(args)
            self.assertEqual(prof.arch, arch)
            self.assertTrue(prof.serial_stdin)
            self.assertIn("qemu-xhci,id=xhci0,p2=4,p3=4", prof.extra_qemu_args)

        def on_send(sess, _data):
            sess.text += "ok-line\nUSBHP_TEST_MARK\n"

        fake = M3Runners__FakeMachineSession(
            usb_hotplug_e2e._build_profile(
                SimpleNamespace(arch="x86_64", qemu="", image="/tmp/disk.img", ovmf="/tmp/fw.fd")
            ),
            on_send=on_send,
        )
        out = usb_hotplug_e2e.shell_cmd(fake, "echo hi", "USBHP_TEST_MARK", timeout=2.0)
        self.assertIn("ok-line", out)

    def test_usb_hotplug_rw_recovery(self) -> None:
        self.assertTrue(usb_hotplug_e2e.check_rw_recovery("M5_RW_OLD_OK\n"))
        self.assertTrue(usb_hotplug_e2e.check_rw_recovery("M5_RW_NEW_OK\n"))
        for bad in (
            "",
            "echo M5_RW_OLD_OK\n",
            "M5_RW_OLD_OK\nM5_RW_NEW_OK\n",
            "M5_RW_BAD\n",
            "M5_RW_NEW_OK\nM5_RW_NEW_OK\n",
        ):
            self.assertFalse(usb_hotplug_e2e.check_rw_recovery(bad))

    def test_usb_hotplug_lockdep_gate(self) -> None:
        phases = set("abcde")
        good = "[lockdep] boot_violations=0 classes=1 edges=1 overflow=0x0\n"
        self.assertTrue(usb_hotplug_e2e.check_lockdep(good, phases))
        self.assertFalse(usb_hotplug_e2e.check_lockdep("", phases))
        self.assertFalse(
            usb_hotplug_e2e.check_lockdep(
                "[lockdep] boot_violations=1 classes=1 edges=1 overflow=0x0\n", phases
            )
        )
        self.assertFalse(
            usb_hotplug_e2e.check_lockdep(
                good + "[lockdep] VIOLATION lock ordering\n", phases
            )
        )
        self.assertFalse(usb_hotplug_e2e.check_lockdep(good, set("abcd")))

    def test_fb_pixel_verify_qmp_error_handling(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            qmp = _FakeQmp(fail_exc=QmpError("screendump failed"))
            res = fb_pixel_verify.dump_and_compare(
                qmp, td, "full", "20261225", fb_pixel_verify.expected_full, tries=1, delay=0.0,
            )
            self.assertIn("error", res)


# ==========================================================================
# Merged from qemutests/test_m4_runners.py
# ==========================================================================

import json
import sys
import tempfile
import time
import unittest
from pathlib import Path
from unittest import mock

from qemutests.harness.machine import MachineProfile, MachineSession



class TestM4MachineSessionExtensions(unittest.TestCase):
    def test_profile_forwards_usb_and_storage_fields(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            p = MachineProfile(
                arch="x86_64",
                firmware="/tmp/OVMF.fd",
                image="/tmp/usb.img",
                cpus=2,
                memory=512,
                snapshot=False,
                serial_stdin=True,
                storage="usb",
                usb_speed="2.0",
                usb_readonly=False,
                usb_hub=True,
                usb_input="hub",
            )
            sess = MachineSession(p, run_dir=tmp)
            cmd = sess.build_command()
            self.assertIn("usb-hub,bus=xhci.0,port=1", cmd)
            self.assertIn("usb-kbd,id=kbd,bus=xhci.0,port=1.3,usb_version=1", cmd)
            self.assertIn("file=/tmp/usb.img,format=raw,if=none,id=usbdisk", cmd)

    def test_argv_override_early_exit_skips_qmp_wait_and_polls_returncode(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            p = MachineProfile(
                arch="x86_64",
                firmware="/tmp/OVMF.fd",
                image="/tmp/disk.img",
                cpus=1,
                serial_stdin=True,
            )
            started = time.monotonic()
            sess = MachineSession(
                p,
                run_dir=tmp,
                timeout_s=5.0,
                argv_override=[sys.executable, "-c", "import sys; sys.exit(7)"],
                qmp_timeout=5.0,
            )
            try:
                sess.start()
                sess.observe(timeout_s=0.2)
                self.assertEqual(sess.returncode, 7)
                self.assertLess(time.monotonic() - started, 2.0)
            finally:
                sess.close()

    def test_send_str_and_observe_timeout_s_alias(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            p = MachineProfile(
                arch="x86_64",
                firmware="/tmp/OVMF.fd",
                image="/tmp/disk.img",
                cpus=1,
                serial_stdin=True,
            )
            code = "import sys; line = sys.stdin.readline(); sys.stdout.write('ECHO:' + line); sys.stdout.flush()"
            sess = MachineSession(
                p,
                run_dir=tmp,
                timeout_s=5.0,
                argv_override=[sys.executable, "-c", code],
            )
            try:
                sess.start()
                sess.send("hello-m4\n")
                deadline = time.monotonic() + 2.0
                while "ECHO:hello-m4" not in sess.text and time.monotonic() < deadline:
                    sess.observe(timeout_s=0.05)
                self.assertIn("ECHO:hello-m4", sess.text)
            finally:
                sess.close()


class TestM4RunnerMigrations(unittest.TestCase):
    def test_ospkg_gcs_profile_builders(self) -> None:
        from qemutests import ospkg_gcs_e2e as gcs

        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            prof_x86 = gcs._build_profile("x86_64", t / "disk.img", t / "OVMF.fd", t)
            self.assertIsInstance(prof_x86, MachineProfile)
            self.assertEqual(prof_x86.arch, "x86_64")
            self.assertTrue(prof_x86.serial_stdin)
            self.assertFalse(prof_x86.snapshot)

            with mock.patch.object(gcs, "generate_diagnostic_dtb") as gen_dtb:
                prof_arm = gcs._build_profile("aarch64", t / "disk.img", t / "AAVMF.fd", t)
                gen_dtb.assert_called_once()
            self.assertEqual(prof_arm.arch, "aarch64")
            self.assertTrue(prof_arm.writable)
            self.assertTrue(prof_arm.serial_stdin)

    def test_ospkg_v2_guest_wraps_machine_session(self) -> None:
        from qemutests import ospkg_v2_e2e as v2

        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            prof = MachineProfile(
                arch="x86_64",
                firmware=str(t / "OVMF.fd"),
                image=str(t / "disk.img"),
                cpus=1,
                snapshot=False,
                serial_stdin=True,
            )
            guest = v2.Guest(prof, t / "boot", 30.0, "x86_64")
            self.assertIsInstance(guest.sess, MachineSession)

    def test_doom_runner_writes_schema_v2_result_json(self) -> None:
        from qemutests.doom_test import DoomRunner
        from qemutests.test_doom_and_monitor_runners_suite import DoomRunner_FakeProcessSession as FakeProcessSession, FakeQMP

        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            img = t / "disk.img"
            fw = t / "OVMF.fd"
            img.write_bytes(b"\x00" * 64)
            fw.write_bytes(b"\x00" * 64)
            out_dir = t / "out"

            def make_sess(**kw):
                return FakeProcessSession(
                    output_lines=["/ # ", "[doom-diag] v=1 nonce=BAD pid=1 seq=1 type=ready"],
                    **kw,
                )

            runner = DoomRunner(
                image=img,
                firmware=fw,
                smp=1,
                timeout=5.0,
                output_dir=out_dir,
                session_factory=make_sess,
                qmp_factory=FakeQMP,
            )
            rc = runner.run()
            self.assertEqual(rc, 1)
            report = json.loads((out_dir / "result.json").read_text(encoding="utf-8"))
            self.assertEqual(report["schema_version"], 2)
            self.assertEqual(report["suite"], "doom")
            self.assertEqual(report["status"], "FAIL")

    def test_m4_runners_do_not_import_process_session(self) -> None:
        runners = [
            "qemutests/doom_test.py",
            "qemutests/monitor_test.py",
            "qemutests/terminal_present_test.py",
            "qemutests/usb_boot.py",
            "qemutests/usb_hid.py",
            "qemutests/ospkg_v2_e2e.py",
            "qemutests/ospkg_gcs_e2e.py",
        ]
        for rel in runners:
            text = Path(rel).read_text(encoding="utf-8")
            self.assertNotIn("from qemutests.harness.process import", text, rel)
            self.assertNotIn("import qemutests.harness.process", text, rel)


# ==========================================================================
# Merged from qemutests/test_m5_runners.py
# ==========================================================================

import json
import sys
import tempfile
import time
import unittest
from argparse import Namespace
from pathlib import Path
from unittest import mock

from qemutests.harness.machine import MachineProfile, MachineSession


M5_RUNNERS = [
    "qemutests/aarch64_ap_scheduler.py",
    "qemutests/aarch64_boot_logo.py",
    "qemutests/aarch64_gic_spi.py",
    "qemutests/aarch64_m1_matrix.py",
    "qemutests/aarch64_m3_probe.py",
    "qemutests/aarch64_network_boot.py",
    "qemutests/aarch64_sched_tick.py",
    "qemutests/aarch64_scheduler.py",
    "qemutests/aarch64_serror.py",
    "qemutests/aarch64_sync_fault.py",
    "qemutests/aarch64_uefi_smp.py",
    "qemutests/aarch64_usb_boot.py",
]


class TestM5RunnerHygiene(unittest.TestCase):
    def test_m5_runners_do_not_import_process_session_or_touch_private_proc(self) -> None:
        for rel in M5_RUNNERS:
            text = Path(rel).read_text(encoding="utf-8")
            self.assertNotIn("from qemutests.harness.process import", text, rel)
            self.assertNotIn("import qemutests.harness.process", text, rel)
            self.assertNotIn("._proc", text, rel)
            self.assertIn("MachineSession", text, rel)


class TestM5RealMachineSessionSmoke(unittest.TestCase):
    def test_aarch64_profile_real_session_wait_for_and_stop(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            prof = MachineProfile(
                arch="aarch64",
                firmware="/tmp/AAVMF.fd",
                image="/tmp/disk.img",
                cpus=2,
                memory=512,
                gic_version=2,
            )
            code = (
                "import sys, time; "
                "sys.stdout.write('A64_READY\\n'); sys.stdout.flush(); "
                "time.sleep(10)"
            )
            sess = MachineSession(
                prof,
                run_dir=tmp,
                timeout_s=5.0,
                argv_override=[sys.executable, "-c", code],
            )
            try:
                sess.start()
                matched = sess.wait_for(lambda t: "A64_READY" in t)
                self.assertTrue(matched)
                self.assertFalse(sess.timed_out)
                sess.observe(0.05)
                self.assertIsNone(sess.returncode)
                sess.stop()
                self.assertTrue(sess.stopped_by_runner)
                self.assertIn("A64_READY", sess.text)
            finally:
                sess.close()

    def test_aarch64_profile_real_session_serial_stdin_roundtrip(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            prof = MachineProfile(
                arch="aarch64",
                firmware="/tmp/AAVMF.fd",
                image="/tmp/disk.img",
                cpus=1,
                memory=512,
                serial_stdin=True,
            )
            code = (
                "import sys; "
                "line = sys.stdin.readline(); "
                "sys.stdout.write('A64_ECHO:' + line); sys.stdout.flush()"
            )
            sess = MachineSession(
                prof,
                run_dir=tmp,
                timeout_s=5.0,
                argv_override=[sys.executable, "-c", code],
            )
            try:
                sess.start()
                sess.send(b"ping-m5\n")
                deadline = time.monotonic() + 2.0
                while "A64_ECHO:ping-m5" not in sess.text and time.monotonic() < deadline:
                    sess.observe(0.05)
                self.assertIn("A64_ECHO:ping-m5", sess.text)
            finally:
                sess.close()


class TestM5SchemaV2Reports(unittest.TestCase):
    def test_aarch64_serror_writes_schema_v2_result_json(self) -> None:
        from qemutests import aarch64_serror as runner

        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            fw = td_path / "fw.fd"
            img = td_path / "disk.img"
            elf = td_path / "kernel.elf"
            fw.write_bytes(b"fw")
            img.write_bytes(b"img")
            elf.write_bytes(b"elf")

            fake_session = mock.MagicMock()
            fake_session.text = "UEFI: booting OS01\n"
            fake_session.timed_out = True
            fake_session.stopped_by_runner = False
            fake_session.returncode = None
            fake_session.qmp = None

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
            with mock.patch.object(runner, "verify_image_kernel_sha256", return_value="abc"), \
                 mock.patch.object(
                     runner, "read_serror_elf_symbols",
                     return_value=(0xFFFF000040081234, 0xFFFF000040082000, 0x10),
                 ), \
                 mock.patch.object(runner, "MachineSession", return_value=fake_session):
                rc = runner.run_case(args, build_dir=None, profile="aarch64-clang")

            self.assertEqual(rc, 1)
            report_path = td_path / "logs" / "el1h" / "result.json"
            self.assertTrue(report_path.is_file())
            report = json.loads(report_path.read_text(encoding="utf-8"))
            self.assertEqual(report["schema_version"], 2)
            self.assertEqual(report["suite"], "aarch64-serror-el1h")
            self.assertEqual(report["status"], "TIMEOUT")

    def test_aarch64_network_boot_writes_schema_v2_result_json(self) -> None:
        from qemutests import aarch64_network_boot as runner

        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            fw = td_path / "fw.fd"
            img = td_path / "disk.img"
            fw.write_bytes(b"fw")
            img.write_bytes(b"img")

            fake_session = mock.MagicMock()
            fake_session.text = "UEFI: booting\n"
            fake_session.timed_out = True
            fake_session.stopped_by_runner = True
            fake_session.returncode = None

            args = Namespace(
                qemu="qemu-system-aarch64",
                firmware=str(fw),
                image=str(img),
                log_dir=str(td_path / "logs"),
                profile="aarch64-clang",
            )
            with mock.patch.object(runner, "generate_diagnostic_dtb", return_value=str(td_path / "d.dtb")), \
                 mock.patch.object(runner, "MachineSession", return_value=fake_session):
                errors, _ = runner.run_mode("off", args, td_path / "logs", runner._sha256(img))

            self.assertTrue(errors)
            report_path = td_path / "logs" / "mode-off" / "result.json"
            self.assertTrue(report_path.is_file())
            report = json.loads(report_path.read_text(encoding="utf-8"))
            self.assertEqual(report["schema_version"], 2)
            self.assertEqual(report["suite"], "aarch64-network-boot-off")
            self.assertEqual(report["status"], "TIMEOUT")

    def test_aarch64_ap_scheduler_writes_schema_v2_result_json(self) -> None:
        from qemutests import aarch64_ap_scheduler as runner

        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            fw = td_path / "fw.fd"
            img = td_path / "disk.img"
            elf = td_path / "kernel.elf"
            fw.write_bytes(b"fw")
            img.write_bytes(b"img")
            elf.write_bytes(b"elf")
            paths = {"firmware": str(fw), "image": str(img), "elf": str(elf)}

            fake_session = mock.MagicMock()
            fake_session.text = ""
            fake_session.timed_out = True
            fake_session.stopped_by_runner = True
            fake_session.returncode = None

            args = Namespace(
                qemu="qemu-system-aarch64",
                log_dir=str(td_path / "logs"),
                build_dir=None,
                profile="aarch64-clang",
                phase="ap",
            )
            with mock.patch.object(runner, "generate_diagnostic_dtb", return_value=str(td_path / "d.dtb")):
                rc_fatal = runner.run_fatal_boot(args, paths, session_factory=lambda **kw: fake_session)
                rc_pos, _ = runner.run_positive_boot(args, paths, 2, 1, session_factory=lambda **kw: fake_session)

            self.assertEqual(rc_fatal, 1)
            self.assertEqual(rc_pos, 1)
            for sub in ("fatal-owner-cpus-2", "positive-cpus-2-run-1"):
                report_path = td_path / "logs" / sub / "result.json"
                self.assertTrue(report_path.is_file(), sub)
                report = json.loads(report_path.read_text(encoding="utf-8"))
                self.assertEqual(report["schema_version"], 2)
                self.assertEqual(report["suite"], "aarch64-ap-sched")
                self.assertEqual(report["status"], "TIMEOUT")

    def test_aarch64_usb_boot_writes_schema_v2_result_json(self) -> None:
        from qemutests import aarch64_usb_boot as runner

        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            fw = td_path / "fw.fd"
            img = td_path / "disk.img"
            build_dir = td_path / "build"
            fw.write_bytes(b"fw")
            img.write_bytes(b"img")

            fake_session = mock.MagicMock()
            fake_session.text = ""
            fake_session.timed_out = True
            fake_session.stopped_by_runner = True
            fake_session.returncode = None
            fake_session.wait_for.return_value = False

            with mock.patch.object(runner, "_prepare_wrong_esp_image", return_value="00000000-0000-0000-0000-000000000000"), \
                 mock.patch.object(runner, "_make_decoy_image"), \
                 mock.patch.object(runner, "generate_diagnostic_dtb", return_value=str(td_path / "d.dtb")), \
                 mock.patch.object(runner, "MachineSession", return_value=fake_session):
                rc = runner._run_one_case(
                    "wrong-esp-type",
                    qemu="qemu-system-aarch64",
                    firmware=fw,
                    image=img,
                    build_dir=build_dir,
                    timeout=5.0,
                    profile="aarch64-clang",
                )

            self.assertEqual(rc, 1)
            reports = list(build_dir.rglob("result.json"))
            self.assertEqual(len(reports), 1)
            report = json.loads(reports[0].read_text(encoding="utf-8"))
            self.assertEqual(report["schema_version"], 2)
            self.assertEqual(report["suite"], "aarch64-usb-boot-wrong-esp-type")
            self.assertEqual(report["status"], "TIMEOUT")


if __name__ == "__main__":
    import unittest
    unittest.main()
