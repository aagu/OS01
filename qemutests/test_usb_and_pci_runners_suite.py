"""Consolidated USB boot, USB HID, AArch64 USB boot, and AArch64 PCIe runner tests."""

from __future__ import annotations

TEST_MANIFEST = {
    "id": "qemutests.test_usb_and_pci_runners_suite",
    "layer": "harness",
    "subsystem": "usb",
    "scenarios": [
        "drivers.pci.ecam_virt_lspci",
        "drivers.pci.no_ecam_graceful_fallback",
        "drivers.usb.aarch64.boot",
        "drivers.usb.aarch64.devfs",
        "test_framework.boot_runners.unit",
        "test_framework.qemu_runners.unit"
    ],
    "tier": "pr"
}


# ==========================================================================
# Merged from qemutests/test_usb_boot_runner.py
# ==========================================================================

import argparse
import contextlib
import io
import json
from pathlib import Path
import re
import shutil
import sys
import tempfile
import time
import unittest
from unittest import mock
import uuid


_usb_boot_runner___ROOT = Path(__file__).resolve().parents[1]
if str(_usb_boot_runner___ROOT) not in sys.path:
    sys.path.insert(0, str(_usb_boot_runner___ROOT))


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

from qemutests import usb_boot as ub


# ── Serial fragments as the guest actually prints them ──────────────
# The xHCI lines come from kernel/arch/x86_64/driver/xhci.c; the MSC and
# boot-scan lines come from kernel/driver/usb_msc.c and kernel/fs/boot.c.
SPEED = "[xhci] port 1: connected, reset complete, speed=3\n"
CONFIG = (
    "[xhci] slot 1: configured with config 1 "
    "(iface class 08:06, ep_count=2)\n"
)
MSC_USBA = "usb_msc: usba: 131072 sectors, 512-byte blocks\n"

_usb_boot_runner__ESP_GUID = "11111111-2222-3333-4444-555555555555"
_usb_boot_runner__OTHER_GUID = "99999999-8888-7777-6666-555555555555"

# The runner derives its four partition markers from uuid4(); pin them so
# the unit tests can build a matching serial stream.
_MARKER_UUIDS = (
    uuid.UUID(int=1),
    uuid.UUID(int=2),
    uuid.UUID(int=3),
    uuid.UUID(int=4),
)
_usb_boot_runner__ROOT_MARKER = f"USB_ROOT_MARKER_{_MARKER_UUIDS[0].hex[:12]}"
_usb_boot_runner__ESP_MARKER = f"USB_ESP_MARKER_{_MARKER_UUIDS[1].hex[:12]}"


def _readonly_stream(
    guid: str = _usb_boot_runner__ESP_GUID,
    root_marker: str = _usb_boot_runner__ROOT_MARKER,
    esp_marker: str = _usb_boot_runner__ESP_MARKER,
) -> str:
    """A USB-only boot that satisfies the whole readonly evidence chain."""
    return (
        f"UEFI: ESP GUID={guid}\n"
        + SPEED
        + CONFIG
        + MSC_USBA
        + "fs: boot scan first_disk=usba candidates=1\n"
        + "fs: boot disk selected by GUID (usba), root=usba2 boot=usba1 (/boot ok)\n"
        + "# cat /usb-root.txt /boot/USBESP.TXT\n"
        + f"{root_marker}\n"
        + f"{esp_marker}\n"
        + "===PROC_DEVICES===\n"
        + "Version: 1\n"
        + "summary buses=4 devices=8 bound=3 failed=0 unbound=5 quarantined=0\n"
        + "root_diag stage=mounted source=firmware-guid candidates=1 disk=usba part=usba2 err=0\n"
        + "dev id=5 name=pci:0000:00:04.0 bus=pci class=none driver=xhci state=bound pm=active err=0 refs=2 opens=0\n"
        + "  res mmio 0xfebc0000..0xfebc3fff size=0x4000 flags=0x0 name=bar0\n"
        + "===END_PROC_DEVICES===\n"
        + "# "
    )


class EnumerationEvidenceTests(unittest.TestCase):
    def test_positive_in_order(self) -> None:
        self.assertTrue(ub._xhci_enumeration_evidence(SPEED + CONFIG))

    def test_non_evidence_streams_rejected(self) -> None:
        """Every stream that is not enumeration evidence must be rejected.

        One subTest per non-evidence stream:

        * only OVMF boot-manager text;
        * the config and speed markers in the wrong order;
        * a speed that is not exactly 3;
        * an empty stream.
        """
        ovmf = (
            "BdsDxe: loading Boot0001 \"UEFI QEMU HARDDISK\"\n"
            "BdsDxe: starting Boot0001 \"UEFI QEMU HARDDISK\"\n"
            "UEFI Interactive Shell v2.2\n"
        )
        cases = [
            ("ovmf-only-text-is-not-evidence", ovmf),
            ("markers-out-of-order-are-rejected", CONFIG + SPEED),
            ("speed-must-be-exactly-3",
             "[xhci] port 1: connected, reset complete, speed=30\n" + CONFIG),
            ("empty-stream-is-not-evidence", ""),
        ]
        for name, stream in cases:
            with self.subTest(case=name):
                self.assertFalse(ub._xhci_enumeration_evidence(stream))


class UsbArgvTests(unittest.TestCase):
    def setUp(self) -> None:
        self.firmware = Path("/tmp/profile/firmware/OVMF.fd")
        self.disk = Path("/tmp/profile/image/disk.img")
        self.argv = ub.usb_argv(
            "qemu-system-x86_64", self.firmware, self.disk, 3
        )

    def _option_value(self, option: str) -> str:
        index = self.argv.index(option)
        return self.argv[index + 1]

    def _drives(self) -> list[str]:
        return [
            self.argv[i + 1]
            for i, arg in enumerate(self.argv)
            if arg == "-drive" and i + 1 < len(self.argv)
        ]

    def test_uses_supplied_qemu_machine_memory_and_smp(self) -> None:
        self.assertEqual(self.argv[0], "qemu-system-x86_64")
        self.assertEqual(self._option_value("-M"), "q35")
        self.assertEqual(self._option_value("-m"), "512")
        self.assertEqual(self._option_value("-smp"), "3")

    def test_usb_xhci_storage_topology(self) -> None:
        joined = " ".join(self.argv)
        self.assertIn("qemu-xhci,id=xhci,p2=4,p3=0", joined)
        self.assertIn(
            "usb-storage,drive=usbdisk,bus=xhci.0,port=1,bootindex=0", joined
        )

    def test_serial_is_stdio_and_headless(self) -> None:
        self.assertEqual(self._option_value("-serial"), "stdio")
        self.assertEqual(self._option_value("-display"), "none")
        self.assertIn("-no-reboot", self.argv)
        self.assertIn("-no-shutdown", self.argv)

    def test_pflash_is_read_only_and_names_the_firmware(self) -> None:
        pflash = [d for d in self._drives() if d.startswith("if=pflash")]
        self.assertEqual(len(pflash), 1)
        self.assertIn("readonly=on", pflash[0])
        self.assertIn(f"file={self.firmware}", pflash[0])

    def test_exactly_one_non_pflash_drive(self) -> None:
        non_pflash = [d for d in self._drives() if not d.startswith("if=pflash")]
        self.assertEqual(len(non_pflash), 1)
        usb = non_pflash[0]
        self.assertIn(f"file={self.disk}", usb)
        self.assertIn("format=raw", usb)
        self.assertIn("if=none", usb)
        self.assertIn("id=usbdisk", usb)
        self.assertIn("readonly=on", usb)

    def test_rng_is_wired_to_host_urandom(self) -> None:
        joined = " ".join(self.argv)
        self.assertIn(
            "rng-random,filename=/dev/urandom,id=rng0", joined
        )
        self.assertIn("virtio-rng-pci,rng=rng0", joined)

    def test_no_ahci_or_other_boot_disk_leaks_in(self) -> None:
        joined = " ".join(self.argv)
        for banned in ("ahci", "ide-hd", "virtio-blk", "if=ide", "-boot"):
            with self.subTest(banned=banned):
                self.assertNotIn(banned, joined)


class FakeSession:
    """ProcessSession stand-in that mirrors the real EOF/deadline contract.

    ``wait_for`` on EOF without a predicate match does NOT return early in
    the real session — it keeps polling until the absolute deadline and
    then sets ``timed_out``.  ``observe`` is the API that returns as soon
    as an exited child has been reaped, exposing ``returncode``.
    """

    def __init__(
        self,
        stream: str = "",
        *,
        exited_after: int | None = None,
    ) -> None:
        self._stream = stream
        self._exited_after = exited_after
        self.argv: list[str] = []
        self.run_dir: Path | None = None
        self.timeout_s = 0.0
        self.text = ""
        self.returncode: int | None = None
        self.stopped_by_runner = False
        self.timed_out = False
        self.deadline = float("inf")
        self.observe_log: list[float] = []
        self.stopped = False
        self.closed = False
        self.started = False
        self._cursor = 0

    def start(self) -> None:
        self.started = True
        self._cursor = 0
        self.text = ""
        assert self.run_dir is not None
        run_dir = self.run_dir
        run_dir.mkdir(parents=True, exist_ok=True)
        (run_dir / "stdout.log").write_text(self._stream)
        (run_dir / "stderr.log").write_text("")
        self.deadline = time.monotonic() + self.timeout_s

    def wait_for(self, predicate) -> str:
        self.text = self._stream
        if predicate(self.text[self._cursor :]):
            self._cursor = len(self.text)
            return self.text
        # Real ProcessSession.wait_for keeps polling until the deadline
        # when EOF arrives without a match.  The fake cannot sleep, so it
        # models the end state directly.
        self.timed_out = True
        return ""

    def observe(self, seconds: float) -> str:
        self.observe_log.append(seconds)
        self.text = self._stream
        # The real observe() returns immediately and reaps the child once
        # it has exited, making returncode available.
        if self._exited_after is not None and self.returncode is None:
            self.returncode = self._exited_after
        return ""

    def send(self, data: bytes) -> None:
        pass

    def stop(self) -> int | None:
        self.stopped = True
        if self.returncode is None:
            self.stopped_by_runner = True
            self.returncode = -15
        return self.returncode

    def close(self) -> None:
        self.closed = True


def _write_runner_args(
    tmp: Path,
    *,
    firmware_exists: bool = True,
    disk_exists: bool = True,
    case: str = "readonly",
    timeout: float = 5.0,
) -> argparse.Namespace:
    firmware = tmp / "firmware" / "OVMF.fd"
    disk = tmp / "image" / "disk.img"
    firmware.parent.mkdir(parents=True, exist_ok=True)
    disk.parent.mkdir(parents=True, exist_ok=True)
    if firmware_exists:
        firmware.write_bytes(b"OVMF")
    if disk_exists:
        disk.write_bytes(b"disk")
    return argparse.Namespace(
        case=case,
        qemu="qemu-system-x86_64",
        firmware=str(firmware),
        disk=str(disk),
        smp=2,
        log_dir=str(tmp / "run"),
        timeout=timeout,
    )


def _fake_prepare_image(source, destination, root_marker, esp_marker):
    """Stand-in for the real image preparation.

    The unit tests never touch a real image; the runner only needs the
    ESP GUID that prepare_image reports back.
    """
    Path(destination).write_bytes(b"prepared")
    return uuid.UUID(_usb_boot_runner__ESP_GUID)


class SerialTailTests(unittest.TestCase):
    """The runner must surface the guest console when a case fails.

    A red CI job used to report only "timeout before <case> evidence":
    the suite's run directory lives under build/<profile>/test-results/,
    which no artifact glob covered, so the guest console was invisible.
    """

    def test_tail_keeps_the_last_non_blank_lines(self) -> None:
        serial = "\n".join("boot line %d" % i for i in range(10))
        self.assertEqual(
            ub.serial_tail(serial, lines=3).splitlines(),
            ["boot line 7", "boot line 8", "boot line 9"],
        )

    def test_tail_drops_blank_lines_and_carriage_returns(self) -> None:
        serial = "first\r\n\r\n   \r\nsecond\r\n"
        self.assertEqual(ub.serial_tail(serial), "first\nsecond")

    def test_empty_serial_has_no_tail(self) -> None:
        self.assertEqual(ub.serial_tail(""), "")


class RunnerTests(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = Path(tempfile.mkdtemp(prefix="usb-boot-runner-"))
        self.addCleanup(shutil.rmtree, self.tmp, ignore_errors=True)

    def _run(
        self,
        stream: str,
        *,
        exited_after: int | None = None,
        **kwargs,
    ):
        args = _write_runner_args(self.tmp, **kwargs)
        session = FakeSession(stream, exited_after=exited_after)
        calls: list[dict] = []

        def factory(**call_kwargs):
            calls.append(call_kwargs)
            session.argv = call_kwargs["argv"]
            session.run_dir = Path(call_kwargs["run_dir"])
            session.timeout_s = call_kwargs["timeout_s"]
            return session

        with mock.patch.object(
            ub, "prepare_image", side_effect=_fake_prepare_image
        ), mock.patch.object(
            ub.uuid, "uuid4", side_effect=list(_MARKER_UUIDS)
        ):
            rc = ub.run_case(args, session_factory=factory)
        return rc, session, args, calls

    def test_readonly_evidence_passes_and_retains_artifacts(self) -> None:
        stream = _readonly_stream()
        rc, session, args, calls = self._run(stream)
        self.assertEqual(rc, 0)
        self.assertEqual(len(calls), 1)
        self.assertTrue(session.stopped)
        self.assertTrue(session.closed)
        # Poll slices precede the single full observation window.
        self.assertEqual(session.observe_log[-1], ub.OBSERVE_SECONDS)
        self.assertTrue(
            all(s <= ub.POLL_SECONDS for s in session.observe_log[:-1])
        )
        run_dir = Path(args.log_dir)
        self.assertEqual((run_dir / "serial.log").read_text(), stream)
        self.assertEqual(
            json.loads((run_dir / "argv.json").read_text()), session.argv
        )
        meta = json.loads((run_dir / "metadata.json").read_text())
        self.assertEqual(meta["result"], "PASS")
        self.assertEqual(meta["case"], "readonly")
        self.assertEqual(meta["errors"], [])
        # The retired M0 checkpoint must not come back.
        self.assertNotIn("firmware", ub.CASES)

    def test_timeout_with_noisy_child_fails_without_extending_deadline(self) -> None:
        noise = "".join(f"spam line {i}\n" for i in range(20000))
        started = time.monotonic()
        rc, session, args, _ = self._run(noise, timeout=0.05)
        elapsed = time.monotonic() - started
        self.assertEqual(rc, 1)
        # The absolute deadline is authoritative: 20k noisy lines cannot
        # extend it, and the full observation window must not run.
        self.assertLess(elapsed, 1.0)
        self.assertNotIn(ub.OBSERVE_SECONDS, session.observe_log)
        self.assertEqual(session.timeout_s, 0.05)
        run_dir = Path(args.log_dir)
        self.assertEqual((run_dir / "serial.log").read_text(), noise)
        meta = json.loads((run_dir / "metadata.json").read_text())
        self.assertEqual(meta["result"], "FAIL")
        self.assertTrue(meta["timed_out"])
        self.assertTrue(
            any("timeout" in err.lower() or "deadline" in err.lower()
                for err in meta["errors"]),
            meta["errors"],
        )

    def test_failing_case_reports_the_guest_serial_tail(self) -> None:
        noise = "".join("boot line %d\n" % i for i in range(200))
        args = _write_runner_args(self.tmp, timeout=0.05)
        session = FakeSession(noise)
        calls: list[dict] = []

        def factory(**call_kwargs):
            calls.append(call_kwargs)
            session.argv = call_kwargs["argv"]
            session.run_dir = Path(call_kwargs["run_dir"])
            session.timeout_s = call_kwargs["timeout_s"]
            return session

        stderr = io.StringIO()
        with mock.patch.object(
            ub, "prepare_image", side_effect=_fake_prepare_image
        ), mock.patch.object(
            ub.uuid, "uuid4", side_effect=list(_MARKER_UUIDS)
        ), contextlib.redirect_stderr(stderr):
            rc = ub.run_case(args, session_factory=factory)

        self.assertEqual(rc, 1)
        reported = stderr.getvalue()
        self.assertIn("[usb-boot] serial tail:", reported)
        self.assertIn("boot line 199", reported)
        meta = json.loads((Path(args.log_dir) / "metadata.json").read_text())
        self.assertEqual(meta["result"], "FAIL")
        self.assertIn("boot line 199", meta["serial_tail"])

    def test_inspect_snapshot_failure_names_the_unmet_sub_check(self) -> None:
        # The whole boot evidence matches, but the /proc/devices snapshot
        # never proves the claim.  The gate must say so instead of
        # reporting a bare timeout.
        stream = _readonly_stream().replace(
            "driver=xhci state=bound", "driver=none state=unbound"
        )
        rc, session, args, _ = self._run(stream, timeout=0.05)
        self.assertEqual(rc, 1)
        run_dir = Path(args.log_dir)
        meta = json.loads((run_dir / "metadata.json").read_text())
        self.assertEqual(meta["result"], "FAIL")
        self.assertTrue(meta["timed_out"])
        joined = " ".join(meta["errors"])
        self.assertIn("timeout after the readonly evidence matched", joined)
        self.assertIn("xhci", joined)
        self.assertNotIn("timeout before readonly evidence", joined)
        self.assertIn("xhci", meta["inspect_failure"])

    def test_early_exit_without_evidence_fails_before_deadline(self) -> None:
        started = time.monotonic()
        rc, session, args, _ = self._run(SPEED, exited_after=0, timeout=5.0)
        elapsed = time.monotonic() - started
        self.assertEqual(rc, 1)
        # Production behavior: observe() reaps the exited child and
        # exposes returncode, so the diagnosis happens long before the
        # 5 s deadline (the old wait_for path burned the whole budget).
        self.assertLess(elapsed, 2.0)
        self.assertTrue(session.stopped)
        self.assertEqual(session.returncode, 0)
        self.assertFalse(session.timed_out)
        meta = json.loads((Path(args.log_dir) / "metadata.json").read_text())
        self.assertEqual(meta["result"], "FAIL")
        self.assertFalse(meta["timed_out"])
        self.assertTrue(
            any("exited early" in err.lower() for err in meta["errors"]),
            meta["errors"],
        )

    def test_real_process_session_detects_early_exit_before_deadline(self) -> None:
        """Exercise the real ProcessSession contract, not a fake.

        The runner's own argv is patched to an immediately-exiting child;
        the default session factory (the real ProcessSession) must reap it
        and produce the early-exit diagnosis well before the 5 s budget.
        """
        args = _write_runner_args(self.tmp, timeout=5.0)
        started = time.monotonic()
        with mock.patch.object(
            ub, "usb_argv", return_value=[sys.executable, "-c", "pass"]
        ), mock.patch.object(
            ub, "prepare_image", side_effect=_fake_prepare_image
        ):
            rc = ub.run_case(args)
        elapsed = time.monotonic() - started
        self.assertEqual(rc, 1)
        self.assertLess(elapsed, 2.0)
        meta = json.loads((Path(args.log_dir) / "metadata.json").read_text())
        self.assertEqual(meta["result"], "FAIL")
        self.assertFalse(meta["timed_out"])
        self.assertTrue(
            any("exited early" in err.lower() for err in meta["errors"]),
            meta["errors"],
        )
        self.assertEqual(
            (Path(args.log_dir) / "serial.log").read_text(), ""
        )

    def test_serial_is_retained_on_failure_and_child_is_reaped(self) -> None:
        stream = "kernel started but no USB evidence\n"
        rc, session, args, _ = self._run(stream, exited_after=1)
        self.assertEqual(rc, 1)
        self.assertTrue(session.stopped)
        self.assertIsNotNone(session.returncode)
        self.assertEqual(
            (Path(args.log_dir) / "serial.log").read_text(), stream
        )

    def test_pre_spawn_errors_fail_before_spawn(self) -> None:
        """Every pre-spawn configuration error must fail before spawning.

        One subTest per broken input:

        * the firmware file is absent;
        * the disk image is absent;
        * the requested case does not exist.
        """
        cases = [
            ("absent-firmware", {"firmware_exists": False}),
            ("absent-disk", {"disk_exists": False}),
            ("unknown-case", {"case": "bogus"}),
        ]
        for name, runner_kwargs in cases:
            with self.subTest(case=name):
                args = _write_runner_args(self.tmp, **runner_kwargs)
                calls: list[dict] = []
                rc = ub.run_case(
                    args, session_factory=lambda **kw: calls.append(kw))
                self.assertEqual(rc, 2)
                self.assertEqual(calls, [])

    def _assert_pre_spawn_error(self, mutate) -> None:
        args = _write_runner_args(self.tmp)
        mutate(args)
        calls: list[dict] = []
        rc = ub.run_case(args, session_factory=lambda **kw: calls.append(kw))
        self.assertEqual(rc, 2)
        self.assertEqual(calls, [])

    def test_bad_smp_fails_before_spawn(self) -> None:
        for value in (0, -1, "two", None):
            with self.subTest(smp=value):
                self._assert_pre_spawn_error(
                    lambda args, v=value: setattr(args, "smp", v)
                )

    def test_bad_timeout_fails_before_spawn(self) -> None:
        for value in (0, -1.0, "soon", None, float("inf"), float("nan")):
            with self.subTest(timeout=value):
                self._assert_pre_spawn_error(
                    lambda args, v=value: setattr(args, "timeout", v)
                )


class MakeTopologyDriftTests(unittest.TestCase):
    """`run-usb` (Make) and the gate runner must not drift apart."""

    def test_qemu_usb_disk_matches_shared_builder(self) -> None:
        text = _component_makefiles(_usb_boot_runner___ROOT)
        usb_match = re.search(
            r"^ifeq \(\$\(BOOT_METHOD\),usb\)\nQEMU_STORAGE_ARGS = (.*?)\nelse",
            text,
            re.MULTILINE | re.DOTALL,
        )
        rng_match = re.search(
            r"^QEMU_RNG_ARGS = (.*?)\nQEMU_COMMON_ARGS",
            text,
            re.MULTILINE | re.DOTALL,
        )
        self.assertIsNotNone(usb_match, "QEMU_STORAGE_ARGS (usb) assignment not found")
        self.assertIsNotNone(rng_match, "QEMU_RNG_ARGS assignment not found")
        make_tokens = set(
            (usb_match.group(1) + " " + rng_match.group(1)).replace("\\\n", " ").split()
        )

        argv = ub.usb_argv(
            "qemu-system-x86_64", Path("/fw/OVMF.fd"), Path("/img/disk.img"), 2
        )
        argv_tokens = set(argv)

        for token in (
            "qemu-xhci,id=xhci,p2=4,p3=0",
            "usb-storage,drive=usbdisk,bus=xhci.0,port=1,bootindex=0",
            "rng-random,filename=/dev/urandom,id=rng0",
            "virtio-rng-pci,rng=rng0",
        ):
            with self.subTest(token=token):
                self.assertIn(token, make_tokens)
                self.assertIn(token, argv_tokens)

        self.assertTrue(any("id=usbdisk" in t for t in make_tokens))
        self.assertTrue(any("id=usbdisk" in t for t in argv_tokens))
        self.assertTrue(any("readonly=on" in t for t in make_tokens))


class CliTests(unittest.TestCase):
    def test_parse_args_accepts_the_documented_cli(self) -> None:
        args = ub.parse_args(
            [
                "--case", "readonly",
                "--qemu", "qemu-system-x86_64",
                "--firmware", "/fw/OVMF.fd",
                "--disk", "/img/disk.img",
                "--smp", "2",
                "--log-dir", "/logs/run",
                "--timeout", "120",
            ]
        )
        self.assertEqual(args.case, "readonly")
        self.assertEqual(args.smp, 2)
        self.assertEqual(args.timeout, 120.0)

    def test_parse_args_rejects_the_retired_firmware_case(self) -> None:
        with self.assertRaises(SystemExit):
            ub.parse_args(
                [
                    "--case", "firmware",
                    "--qemu", "qemu-system-x86_64",
                    "--firmware", "/fw/OVMF.fd",
                    "--disk", "/img/disk.img",
                    "--smp", "2",
                    "--log-dir", "/logs/run",
                ]
            )

    def test_parse_args_default_timeout_is_120(self) -> None:
        args = ub.parse_args(
            [
                "--qemu", "qemu-system-x86_64",
                "--firmware", "/fw/OVMF.fd",
                "--disk", "/img/disk.img",
                "--smp", "1",
                "--log-dir", "/logs/run",
            ]
        )
        self.assertEqual(args.case, "readonly")
        self.assertEqual(args.timeout, 120.0)


class ReadonlyCaseTests(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = Path(tempfile.mkdtemp(prefix="usb-boot-ro-"))
        self.addCleanup(shutil.rmtree, self.tmp, ignore_errors=True)

    def test_gpt_partition_offset_calculation(self) -> None:
        import struct
        import uuid

        img = self.tmp / "gpt.img"
        data = bytearray(4096 * 512)
        # Protective MBR + GPT header at LBA 1
        esp_guid = uuid.UUID("11111111-2222-3333-4444-555555555555")
        root_guid = uuid.UUID("aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee")
        esp_type = uuid.UUID("C12A7328-F81F-11D2-BA4B-00A0C93EC93B")
        linux_type = uuid.UUID("0FC63DAF-8483-4772-8E79-3D69D8477DE4")

        # Write GPT header at LBA 1 (offset 512)
        hdr = bytearray(92)
        hdr[0:8] = b"EFI PART"
        struct.pack_into("<II", hdr, 8, 0x00010000, 92)
        struct.pack_into("<QQQQ", hdr, 24, 1, 4095, 34, 4062)
        struct.pack_into("<QIII", hdr, 72, 2, 128, 128, 0)
        data[512 : 512 + 92] = hdr

        # Entry 0 (ESP): LBA 2048..3071
        e0 = bytearray(128)
        e0[0:16] = esp_type.bytes_le
        e0[16:32] = esp_guid.bytes_le
        struct.pack_into("<QQ", e0, 32, 2048, 3071)
        data[1024 : 1024 + 128] = e0

        # Entry 1 (root): LBA 3072..4061
        e1 = bytearray(128)
        e1[0:16] = linux_type.bytes_le
        e1[16:32] = root_guid.bytes_le
        struct.pack_into("<QQ", e1, 32, 3072, 4061)
        data[1024 + 128 : 1024 + 256] = e1

        img.write_bytes(data)
        info = ub.read_gpt_info(img)
        self.assertEqual(info["esp_guid"], esp_guid)
        self.assertEqual(info["esp_offset"], 2048 * 512)
        self.assertEqual(info["esp_size"], (3071 - 2048 + 1) * 512)
        self.assertEqual(info["root_offset"], 3072 * 512)
        self.assertEqual(info["root_size"], (4061 - 3072 + 1) * 512)

    def test_readonly_requires_the_whole_chain(self) -> None:
        root_marker = _usb_boot_runner__ROOT_MARKER
        esp_marker = _usb_boot_runner__ESP_MARKER

        # 1. The full chain passes.
        valid = _readonly_stream()
        self.assertTrue(
            ub.readonly_evidence(valid, _usb_boot_runner__ESP_GUID, root_marker, esp_marker)
        )

        # 2. Prompt without both standalone marker lines fails
        stream_no_markers = (
            "usb_msc: usba: 131072 sectors, 512-byte blocks\n"
            "# "
        )
        self.assertFalse(
            ub.readonly_evidence(
                stream_no_markers, _usb_boot_runner__ESP_GUID, root_marker, esp_marker
            )
        )

        # 3. Input echo containing markers on the command line fails
        stream_echo_only = (
            "usb_msc: usba: 131072 sectors, 512-byte blocks\n"
            f"# echo {root_marker} {esp_marker}\n"
            "# "
        )
        self.assertFalse(
            ub.readonly_evidence(
                stream_echo_only, _usb_boot_runner__ESP_GUID, root_marker, esp_marker
            )
        )

        # 4. The M0 enumeration proof is required: no xHCI lines, no pass.
        self.assertFalse(
            ub.readonly_evidence(
                "\n".join(l for l in valid.splitlines() if not l.startswith("[xhci]"))
                + "\n",
                _usb_boot_runner__ESP_GUID,
                root_marker,
                esp_marker,
            )
        )

        # 5. The MSC publish must precede the GUID selection.
        self.assertFalse(
            ub.readonly_evidence(
                valid.replace(MSC_USBA, ""), _usb_boot_runner__ESP_GUID, root_marker, esp_marker
            )
        )

        # 6. The GUID-selected root mount is required.
        self.assertFalse(
            ub.readonly_evidence(
                "\n".join(
                    l for l in valid.splitlines() if "selected by GUID" not in l
                )
                + "\n",
                _usb_boot_runner__ESP_GUID,
                root_marker,
                esp_marker,
            )
        )

        # 7. A different ESP GUID fails.
        self.assertFalse(
            ub.readonly_evidence(valid, _usb_boot_runner__OTHER_GUID, root_marker, esp_marker)
        )


class DualCaseTests(unittest.TestCase):
    def test_parse_args_accepts_dual_and_ahci_with_ahci_disk(self) -> None:
        for case in ("dual", "ahci"):
            args = ub.parse_args(
                [
                    "--case", case,
                    "--qemu", "qemu-system-x86_64",
                    "--firmware", "/fw/OVMF.fd",
                    "--disk", "/img/usb.img",
                    "--ahci-disk", "/img/ahci.img",
                    "--smp", "2",
                    "--log-dir", "/logs/run",
                ]
            )
            self.assertEqual(args.case, case)
            self.assertEqual(args.ahci_disk, "/img/ahci.img")

    def test_dual_argv_topology(self) -> None:
        argv = ub.dual_argv(
            "qemu-system-x86_64",
            Path("/tmp/OVMF.fd"),
            Path("/tmp/usb.img"),
            Path("/tmp/ahci.img"),
            2,
        )
        self.assertIn(
            "file=/tmp/usb.img,format=raw,if=none,id=usbdisk,readonly=on", argv
        )
        self.assertIn(
            "file=/tmp/ahci.img,format=raw,if=none,id=ahcidisk", argv
        )
        self.assertIn(
            "usb-storage,drive=usbdisk,bus=xhci.0,port=1,bootindex=0", argv
        )
        self.assertIn("ide-hd,drive=ahcidisk,bus=ahci.0,bootindex=1", argv)
        self.assertFalse(any(a.startswith("-boot") for a in argv))

    def test_dual_requires_identity_and_content(self) -> None:
        usb_guid = "11111111-2222-3333-4444-555555555555"
        other_guid = "99999999-8888-7777-6666-555555555555"
        root_marker = "USB_ROOT_MARKER_ALPHA"
        esp_marker = "USB_ESP_MARKER_BETA"

        valid = (
            f"UEFI: ESP GUID={usb_guid}\n"
            "fs: boot scan first_disk=hda candidates=2\n"
            "fs: boot disk selected by GUID (usba), root=usba2 boot=usba1 (/boot ok)\n"
            "# cat /usb-root.txt /boot/USBESP.TXT\n"
            f"{root_marker}\n"
            f"{esp_marker}\n"
            "# "
        )
        self.assertTrue(ub.dual_evidence(valid, usb_guid, root_marker, esp_marker))

        # Wrong ESP GUID fails
        self.assertFalse(
            ub.dual_evidence(
                valid.replace(usb_guid, other_guid), usb_guid, root_marker, esp_marker
            )
        )
        # Wrong first_disk (AHCI must be registered first) fails
        self.assertFalse(
            ub.dual_evidence(
                valid.replace("first_disk=hda", "first_disk=usba"),
                usb_guid,
                root_marker,
                esp_marker,
            )
        )
        # Wrong selected disk fails
        self.assertFalse(
            ub.dual_evidence(
                valid.replace(
                    "selected by GUID (usba), root=usba2 boot=usba1",
                    "selected by GUID (hda), root=hda2 boot=hda1",
                ),
                usb_guid,
                root_marker,
                esp_marker,
            )
        )
        # /boot mount failure fails
        self.assertFalse(
            ub.dual_evidence(
                valid.replace("(/boot ok)", "(/boot failed)"),
                usb_guid,
                root_marker,
                esp_marker,
            )
        )
        # Missing marker output fails
        self.assertFalse(
            ub.dual_evidence(
                valid.replace(f"{root_marker}\n", "AHCI_ROOT_MARKER\n"),
                usb_guid,
                root_marker,
                esp_marker,
            )
        )


class SuperspeedAndPersistenceTests(unittest.TestCase):
    def test_superspeed_argv(self) -> None:
        self.assertIn("superspeed", ub.CASES)
        argv = ub.superspeed_argv(
            "qemu-system-x86_64",
            Path("/tmp/OVMF.fd"),
            Path("/tmp/usb.img"),
            2,
        )
        self.assertIn("qemu-xhci,id=xhci,p2=0,p3=4", argv)
        self.assertNotIn("qemu-xhci,id=xhci,p2=4,p3=0", argv)
        self.assertIn(
            "file=/tmp/usb.img,format=raw,if=none,id=usbdisk,readonly=on", argv
        )
        self.assertIn(
            "usb-storage,drive=usbdisk,bus=xhci.0,port=1,bootindex=0", argv
        )

        root_marker = "USB_ROOT_MARKER_SS"
        esp_marker = "USB_ESP_MARKER_SS"
        valid_ss = (
            "[xhci] port 1: connected, reset complete, speed=4\n"
            "[xhci] slot 1: configured with config 1 (iface class 08:06, ep_count=2)\n"
            "usb_msc: usba: 131072 sectors, 512-byte blocks\n"
            "vfs: mounted ext2 on / (usba2)\n"
            "vfs: mounted fat32 on /boot (usba1)\n"
            "# cat /usb-root.txt /boot/USBESP.TXT\n"
            f"{root_marker}\n"
            f"{esp_marker}\n"
            "# "
        )
        self.assertTrue(ub.superspeed_evidence(valid_ss, root_marker, esp_marker))
        self.assertTrue(
            ub.superspeed_evidence(
                valid_ss.replace(
                    "connected, reset complete, speed=4",
                    "USB 3 already enabled in U0, speed=4",
                ),
                root_marker,
                esp_marker,
            )
        )
        # speed=3 must be rejected in SuperSpeed test
        self.assertFalse(
            ub.superspeed_evidence(
                valid_ss.replace("speed=4", "speed=3"), root_marker, esp_marker
            )
        )

    def test_persistence_evidence(self) -> None:
        self.assertIn("persistence", ub.CASES)
        marker = "USB_PERSIST_MARKER_123456"

        boot1_ok = (
            f"# /bin/usb-boot-probe {marker}\n"
            "USB_WRITE_SYNC_OK\n"
            "# "
        )
        self.assertTrue(ub.persistence_boot1_evidence(boot1_ok))
        # Missing write/flush acknowledgement fails
        self.assertFalse(
            ub.persistence_boot1_evidence(f"# /bin/usb-boot-probe {marker}\n# ")
        )

        boot2_ok = (
            "# cat /usb-persist.txt\n"
            f"{marker}\n"
            "# "
        )
        self.assertTrue(ub.persistence_boot2_evidence(boot2_ok, marker))
        # Echoed command string alone is never evidence
        self.assertFalse(
            ub.persistence_boot2_evidence(
                f"# /bin/usb-boot-probe {marker}\n# ", marker
            )
        )
        self.assertFalse(
            ub.persistence_boot2_evidence(
                f"# echo {marker}\n# ", marker
            )
        )

        valid_trace = (
            "100@1.0:scsi_disk_new_request Command: lun=0 tag=0x11 data=0x2a 0x00 0x00 0x00 0x00 0x10 0x00\n"
            "100@1.1:usb_msd_send_status status 0, tag 0x11, len 13\n"
            "100@1.2:scsi_disk_new_request Command: lun=0 tag=0x12 data=0x35 0x00 0x00 0x00 0x00 0x00 0x00\n"
            "100@1.3:usb_msd_send_status status 0, tag 0x12, len 13\n"
        )
        self.assertTrue(ub.persistence_trace_evidence(valid_trace))
        # Out of order (0x35 before 0x2a) fails
        out_of_order = (
            "100@1.0:scsi_disk_new_request Command: lun=0 tag=0x12 data=0x35 0x00 0x00 0x00 0x00 0x00 0x00\n"
            "100@1.1:usb_msd_send_status status 0, tag 0x12, len 13\n"
            "100@1.2:scsi_disk_new_request Command: lun=0 tag=0x11 data=0x2a 0x00 0x00 0x00 0x00 0x10 0x00\n"
            "100@1.3:usb_msd_send_status status 0, tag 0x11, len 13\n"
        )
        self.assertFalse(ub.persistence_trace_evidence(out_of_order))
        # Missing 0x35 fails
        no_sync = (
            "100@1.0:scsi_disk_new_request Command: lun=0 tag=0x11 data=0x2a 0x00 0x00 0x00 0x00 0x10 0x00\n"
            "100@1.1:usb_msd_send_status status 0, tag 0x11, len 13\n"
        )
        self.assertFalse(ub.persistence_trace_evidence(no_sync))
        # Non-zero status fails
        bad_status = (
            "100@1.0:scsi_disk_new_request Command: lun=0 tag=0x11 data=0x2a 0x00 0x00 0x00 0x00 0x10 0x00\n"
            "100@1.1:usb_msd_send_status status 1, tag 0x11, len 13\n"
            "100@1.2:scsi_disk_new_request Command: lun=0 tag=0x12 data=0x35 0x00 0x00 0x00 0x00 0x00 0x00\n"
            "100@1.3:usb_msd_send_status status 0, tag 0x12, len 13\n"
        )
        self.assertFalse(ub.persistence_trace_evidence(bad_status))
        # Non-zero LUN fails
        bad_lun = (
            "100@1.0:scsi_disk_new_request Command: lun=1 tag=0x11 data=0x2a 0x00 0x00 0x00 0x00 0x10 0x00\n"
            "100@1.1:usb_msd_send_status status 0, tag 0x11, len 13\n"
            "100@1.2:scsi_disk_new_request Command: lun=0 tag=0x12 data=0x35 0x00 0x00 0x00 0x00 0x00 0x00\n"
            "100@1.3:usb_msd_send_status status 0, tag 0x12, len 13\n"
        )
        self.assertFalse(ub.persistence_trace_evidence(bad_lun))


class HubBootTests(unittest.TestCase):
    def test_hub_argv_usb_only(self) -> None:
        self.assertIn("hub", ub.CASES)
        argv = ub.hub_argv(
            "qemu-system-x86_64",
            Path("/tmp/OVMF.fd"),
            Path("/tmp/usb.img"),
            2,
        )
        self.assertIn("qemu-xhci,id=xhci,p2=4,p3=0", argv)
        self.assertIn("usb-hub,bus=xhci.0,port=1", argv)
        self.assertIn(
            "usb-storage,drive=usbdisk,bus=xhci.0,port=1.2,bootindex=0", argv
        )
        self.assertIn(
            "file=/tmp/usb.img,format=raw,if=none,id=usbdisk,readonly=on", argv
        )
        joined = " ".join(argv)
        self.assertNotIn("ide-hd", joined)
        self.assertNotIn("virtio-blk", joined)

    def test_hub_evidence_chain(self) -> None:
        guid = "11111111-2222-3333-4444-555555555555"
        root_marker = "USB_HUB_ROOT_OK"
        esp_marker = "USB_HUB_ESP_OK"
        lines = [
            f"UEFI: ESP GUID={guid}",
            "[xhci-hub] ready bdf=00:03.0 root=1 route=0x00000 slot=1 protocol=usb2 ports=8 ttt=0",
            "[xhci] device bdf=00:03.0 root=1 route=0x00002 slot=2 parent=1 port=2 speed=1 speed_id=1 iface=08:06:50",
            "usb_msc: usba: 395264 sectors, 512-byte blocks",
            "[xhci-msc] disk=usba bdf=00:03.0 slot=2",
            "fs: boot scan first_disk=usba candidates=1",
            "fs: boot disk selected by GUID (usba), root=usba2 boot=usba1 (/boot ok)",
            "# ",
            "# cat /usb-root.txt /boot/USBESP.TXT",
            root_marker,
            esp_marker,
            "# ",
        ]
        self.assertTrue(ub.hub_evidence("\n".join(lines) + "\n", guid, root_marker, esp_marker))

        # Missing any stage
        for idx in (0, 1, 2, 3, 4, 6):
            broken = lines[:idx] + lines[idx + 1 :]
            self.assertFalse(
                ub.hub_evidence("\n".join(broken) + "\n", guid, root_marker, esp_marker),
                f"expected False when line {idx} removed",
            )
        # Swapped hub-ready and device order
        swapped = list(lines)
        swapped[1], swapped[2] = swapped[2], swapped[1]
        self.assertFalse(ub.hub_evidence("\n".join(swapped) + "\n", guid, root_marker, esp_marker))
        # Same slot, different BDF
        bad_bdf = "\n".join(lines).replace("[xhci-msc] disk=usba bdf=00:03.0 slot=2", "[xhci-msc] disk=usba bdf=00:04.0 slot=2")
        self.assertFalse(ub.hub_evidence(bad_bdf + "\n", guid, root_marker, esp_marker))
        # Wrong parent/port or forged direct route
        self.assertFalse(ub.hub_evidence("\n".join(lines).replace("parent=1 port=2", "parent=9 port=2") + "\n", guid, root_marker, esp_marker))
        self.assertFalse(ub.hub_evidence("\n".join(lines).replace("route=0x00002", "route=0x00000") + "\n", guid, root_marker, esp_marker))
        # FATAL rejected
        self.assertFalse(ub.hub_evidence("\n".join(lines) + "\n[boot-3] FATAL stage=fs component=root rc=-19\n", guid, root_marker, esp_marker))

    def test_inspect_devices_evidence_positive_and_negative(self) -> None:
        good_usb = """
===PROC_DEVICES===
Version: 1
summary buses=4 devices=8 bound=3 failed=0 unbound=5 quarantined=0
root_diag stage=mounted source=firmware-guid candidates=1 disk=usba part=usba2 err=0
dev id=5 name=pci:0000:00:04.0 bus=pci class=none driver=xhci state=bound pm=active err=0 refs=2 opens=0
  res mmio 0xfebc0000..0xfebc3fff size=0x4000 flags=0x0 name=bar0
===END_PROC_DEVICES===
"""
        self.assertTrue(
            ub.inspect_devices_evidence(
                good_usb, "usba", "usba2", expected_driver="xhci", expected_bar_size=0x4000
            )
        )
        # Wrong disk/part fails
        self.assertFalse(ub.inspect_devices_evidence(good_usb, "hda", "hda2"))
        # Mismatched BAR size (end-start+1 != size) fails
        bad_bar = good_usb.replace("size=0x4000", "size=0x2000")
        self.assertFalse(
            ub.inspect_devices_evidence(
                bad_bar, "usba", "usba2", expected_driver="xhci", expected_bar_size=0x4000
            )
        )
        # Missing expected BAR width fails
        self.assertFalse(
            ub.inspect_devices_evidence(
                good_usb, "usba", "usba2", expected_driver="xhci", expected_bar_size=0x1000
            )
        )


# ==========================================================================
# Merged from qemutests/test_aarch64_usb_boot.py
# ==========================================================================

import sys
import unittest
from pathlib import Path


_aarch64_usb_boot___ROOT = Path(__file__).resolve().parents[1]
if str(_aarch64_usb_boot___ROOT) not in sys.path:
    sys.path.insert(0, str(_aarch64_usb_boot___ROOT))

from qemutests import aarch64_usb_boot as aub  # noqa: E402
from qemutests.harness.qemu_cmd import build_qemu_aarch64  # noqa: E402

_aarch64_usb_boot__ESP_GUID = "b81ca0b2-c753-9866-0a06-dba28212d425"
_aarch64_usb_boot__OTHER_GUID = "11111111-2222-3333-4444-555555555555"
_aarch64_usb_boot__ROOT_MARKER = "A64_USB_ROOT_MARKER_0001"
_aarch64_usb_boot__ESP_MARKER = "A64_USB_ESP_MARKER_0002"


def _positive_serial(
    *,
    case: str = "usb-only",
    guid_line: str = f"UEFI: ESP GUID=UEFI: ESP GUID={_aarch64_usb_boot__ESP_GUID}{_aarch64_usb_boot__ESP_GUID}",
    first_disk: str | None = None,
    include_msc: bool = True,
    include_echo_only: bool = False,
    include_second_prompt: bool = True,
    late_fatal: str = "",
) -> str:
    if first_disk is None:
        first_disk = "usba" if case == "usb-only" else "hda"
    lines = [
        guid_line,
        "[xhci] device bdf=00:02.0 root=1 route=0x00000 slot=0 parent=1 port=0 speed=0 speed_id=3 iface=08:06:50",
    ]
    if include_msc:
        lines.append("usb_msc: usba: 393216 sectors, 512-byte blocks (QEMU QEMU HARDDISK 2.5+)")
        lines.append("[xhci-msc] disk=usba bdf=00:02.0 slot=1")
    lines.extend([
        f"fs: boot scan first_disk={first_disk} candidates={1 if case == 'usb-only' else 2}",
        "fs: boot disk selected by GUID (usba), root=usba2 boot=usba1 (/boot ok)",
        "BusyBox v1.36.1 (2026-11-27 23:00:00 CST) built-in shell (ash)",
        "",
        f"# /bin/busybox cat /usb-root.txt /boot/USBESP.TXT",
    ])
    if include_echo_only:
        lines[-1] = f"# /bin/busybox cat /usb-root.txt /boot/USBESP.TXT # {_aarch64_usb_boot__ROOT_MARKER} {_aarch64_usb_boot__ESP_MARKER}"
    else:
        lines.append(_aarch64_usb_boot__ROOT_MARKER)
        lines.append(_aarch64_usb_boot__ESP_MARKER)
    if include_second_prompt:
        lines.append("# ")
    if late_fatal:
        lines.append(late_fatal)
    return "\n".join(lines) + "\n"


def _wrong_esp_serial(
    *,
    guid_line: str = f"UEFI: ESP GUID=UEFI: ESP GUID={_aarch64_usb_boot__ESP_GUID}{_aarch64_usb_boot__ESP_GUID}",
    first_disk: str = "hda",
    include_msc: bool = True,
    include_shell: bool = False,
    extra_fatal: str = "",
) -> str:
    lines = [
        guid_line,
        "[xhci] device bdf=00:02.0 root=1 route=0x00000 slot=0 parent=1 port=0 speed=0 speed_id=3 iface=08:06:50",
    ]
    if include_msc:
        lines.append("usb_msc: usba: 393216 sectors, 512-byte blocks (QEMU QEMU HARDDISK 2.5+)")
    lines.extend([
        f"fs: boot scan first_disk={first_disk} candidates=2",
        "fs: no disk matched firmware boot ESP GUID",
        "[boot-3] FATAL stage=fs component=root rc=-2 phase=4 cpu=0",
    ])
    if extra_fatal:
        lines.append(extra_fatal)
    if include_shell:
        lines.append("BusyBox v1.36.1 built-in shell (ash)")
        lines.append("# ")
    return "\n".join(lines) + "\n"


class Aarch64UsbQemuCmdTests(unittest.TestCase):
    def test_usb_only_argv_has_single_disk_and_xhci(self) -> None:
        argv = build_qemu_aarch64(
            firmware="/fw/QEMU_EFI.fd",
            image="/img/usb.img",
            cpus=1,
            dtb="/tmp/virt.dtb",
            storage="usb",
        )
        self.assertIn("qemu-xhci,id=xhci,p2=4,p3=0", argv)
        self.assertIn("usb-storage,drive=usb,bus=xhci.0,port=1,bootindex=0", argv)
        self.assertNotIn("virtio-blk-device,drive=disk", argv)
        self.assertNotIn("virtio-blk-device,drive=decoy,bootindex=1", argv)
        self.assertIn("if=pflash,format=raw,readonly=on,file=/fw/QEMU_EFI.fd", argv)
        self.assertIn("if=none,file=/img/usb.img,format=raw,readonly=on,id=usb", argv)

    def test_dual_argv_has_usb_bootindex0_and_decoy_bootindex1(self) -> None:
        argv = build_qemu_aarch64(
            firmware="/fw/QEMU_EFI.fd",
            image="/img/usb.img",
            cpus=1,
            dtb="/tmp/virt.dtb",
            storage="usb+virtio",
            decoy_image="/img/decoy.img",
        )
        self.assertIn("usb-storage,drive=usb,bus=xhci.0,port=1,bootindex=0", argv)
        self.assertIn("virtio-blk-device,drive=decoy,bootindex=1", argv)
        self.assertIn("if=none,file=/img/decoy.img,format=raw,readonly=on,id=decoy", argv)


class Aarch64UsbCheckerTests(unittest.TestCase):
    def test_adjacent_prefix_and_guid_passes(self) -> None:
        serial = _positive_serial(case="usb-only")
        self.assertEqual(
            aub.check_case("usb-only", serial, _aarch64_usb_boot__ESP_GUID, _aarch64_usb_boot__ROOT_MARKER, _aarch64_usb_boot__ESP_MARKER),
            [],
        )

    def test_dual_passes_with_hda_first_disk_and_usba_root(self) -> None:
        serial = _positive_serial(case="dual", first_disk="hda")
        self.assertEqual(
            aub.check_case("dual", serial, _aarch64_usb_boot__ESP_GUID, _aarch64_usb_boot__ROOT_MARKER, _aarch64_usb_boot__ESP_MARKER),
            [],
        )

    def test_broken_usb_only_serial_fails(self):
        """Every broken usb-only serial must be rejected.

        One subTest per broken shape:

        * the second, adjacent GUID differs from the expected one;
        * the GUID line carries trailing junk;
        * a separate line carries a different GUID;
        * the MSC disk lines are missing;
        * the markers appear only in the echoed command;
        * the second shell prompt is missing;
        * a fatal error arrives after the prompt.
        """
        cases = [
            ("adjacent-second-guid-mismatch",
             {"guid_line":
              f"UEFI: ESP GUID=UEFI: ESP GUID={_aarch64_usb_boot__ESP_GUID}{_aarch64_usb_boot__OTHER_GUID}"}),
            ("trailing-junk-on-guid-line",
             {"guid_line":
              f"UEFI: ESP GUID=UEFI: ESP GUID={_aarch64_usb_boot__ESP_GUID}{_aarch64_usb_boot__ESP_GUID}junk"}),
            ("separate-line-different-guid",
             {"guid_line":
              f"UEFI: ESP GUID={_aarch64_usb_boot__ESP_GUID}\nUEFI: ESP GUID={_aarch64_usb_boot__OTHER_GUID}"}),
            ("missing-msc", {"include_msc": False}),
            ("markers-only-in-command-echo", {"include_echo_only": True}),
            ("missing-second-prompt", {"include_second_prompt": False}),
            ("late-fatal-after-prompt",
             {"late_fatal": "[kernel panic] late failure"}),
        ]
        for name, kwargs in cases:
            with self.subTest(case=name):
                serial = _positive_serial(**kwargs)
                self.assertTrue(aub.check_case(
                    "usb-only", serial, _aarch64_usb_boot__ESP_GUID, _aarch64_usb_boot__ROOT_MARKER, _aarch64_usb_boot__ESP_MARKER))

    def test_wrong_esp_type_negative_case_passes(self) -> None:
        serial = _wrong_esp_serial()
        self.assertEqual(
            aub.check_case("wrong-esp-type", serial, _aarch64_usb_boot__ESP_GUID, _aarch64_usb_boot__ROOT_MARKER, _aarch64_usb_boot__ESP_MARKER),
            [],
        )

    def test_wrong_esp_type_reaching_shell_or_other_fatal_fails(self) -> None:
        self.assertTrue(
            aub.check_case(
                "wrong-esp-type",
                _wrong_esp_serial(include_shell=True),
                _aarch64_usb_boot__ESP_GUID,
                _aarch64_usb_boot__ROOT_MARKER,
                _aarch64_usb_boot__ESP_MARKER,
            )
        )
        self.assertTrue(
            aub.check_case(
                "wrong-esp-type",
                _wrong_esp_serial(extra_fatal="[kernel panic] boom"),
                _aarch64_usb_boot__ESP_GUID,
                _aarch64_usb_boot__ROOT_MARKER,
                _aarch64_usb_boot__ESP_MARKER,
            )
        )

    def test_inspect_devices_evidence_positive_and_negative(self) -> None:
        good = """
===PROC_DEVICES===
Version: 1
summary buses=4 devices=6 bound=3 failed=0 unbound=3 quarantined=0
root_diag stage=mounted source=firmware-guid candidates=2 disk=usba part=usba2 err=0
dev id=2 name=pci:0000:00:02.0 bus=pci class=none driver=xhci state=bound pm=active err=0 refs=2 opens=0
  res mmio 0x10000000..0x10003fff size=0x4000 flags=0x0 name=bar0
dev id=3 name=virtio_blk0 bus=virtio class=block driver=virtio-blk state=bound pm=active err=0 refs=2 opens=0
  res mmio 0x0a003e00..0x0a003fff size=0x200 flags=0x0 name=mmio
===END_PROC_DEVICES===
"""
        self.assertEqual(aub.inspect_devices_evidence(good, expect_virtio=True), [])
        self.assertTrue(aub.inspect_devices_evidence(good.replace("size=0x4000", "size=0x1000"), expect_virtio=True))
        self.assertTrue(aub.inspect_devices_evidence(good.replace("driver=virtio-blk", "driver=none"), expect_virtio=True))


# ==========================================================================
# Merged from qemutests/test_usb_hid_runner.py
# ==========================================================================

import json
import socket
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path
from unittest import mock


_usb_hid_runner___ROOT = Path(__file__).resolve().parents[1]
if str(_usb_hid_runner___ROOT) not in sys.path:
    sys.path.insert(0, str(_usb_hid_runner___ROOT))

from qemutests.harness.qemu_cmd import build_qemu_x86
from qemutests.harness.qmp import QmpClient
from qemutests import usb_hid as uh


class QmpWaitEventTests(unittest.TestCase):
    """Fake Unix-socket tests for QmpClient.wait_event and bounded async queue."""

    def _start_fake_qmp(self, handler):
        tmpdir = tempfile.TemporaryDirectory()
        sock_path = Path(tmpdir.name) / "qmp.sock"
        srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        srv.bind(str(sock_path))
        srv.listen(1)

        def _serve():
            conn, _ = srv.accept()
            with conn:
                handler(conn)

        t = threading.Thread(target=_serve, daemon=True)
        t.start()
        return tmpdir, sock_path, srv, t

    def _handshake(self, conn: socket.socket) -> None:
        conn.sendall(
            (json.dumps({"QMP": {"version": {"qemu": {"micro": 0, "minor": 2, "major": 8}}, "capabilities": []}}) + "\n").encode()
        )
        # read qmp_capabilities
        buf = b""
        while b"\n" not in buf:
            buf += conn.recv(4096)
        conn.sendall((json.dumps({"return": {}}) + "\n").encode())

    def test_device_deleted_before_command_return_is_retained(self) -> None:
        def handler(conn: socket.socket) -> None:
            self._handshake(conn)
            buf = b""
            while b"\n" not in buf:
                buf += conn.recv(4096)
            # Send DEVICE_DELETED *before* the device_del return!
            conn.sendall(
                (json.dumps({"event": "DEVICE_DELETED", "data": {"device": "kbd", "path": "/machine/peripheral/kbd"}}) + "\n").encode()
            )
            conn.sendall((json.dumps({"return": {}}) + "\n").encode())

        tmpdir, sock_path, srv, t = self._start_fake_qmp(handler)
        try:
            client = QmpClient(str(sock_path), timeout=5.0)
            client.connect()
            client.execute("device_del", {"id": "kbd"})
            ev = client.wait_event(
                "DEVICE_DELETED",
                lambda e: e.get("data", {}).get("device") == "kbd",
                deadline=time.monotonic() + 2.0,
            )
            self.assertEqual(ev["data"]["device"], "kbd")
            client.close()
        finally:
            srv.close()
            t.join(timeout=2.0)
            tmpdir.cleanup()

    def test_device_deleted_after_command_return_and_wrong_id_skipped(self) -> None:
        def handler(conn: socket.socket) -> None:
            self._handshake(conn)
            buf = b""
            while b"\n" not in buf:
                buf += conn.recv(4096)
            conn.sendall((json.dumps({"return": {}}) + "\n").encode())
            time.sleep(0.02)
            # Wrong device first, then matching device.
            conn.sendall(
                (json.dumps({"event": "DEVICE_DELETED", "data": {"device": "other"}}) + "\n").encode()
            )
            conn.sendall(
                (json.dumps({"event": "DEVICE_DELETED", "data": {"device": "mouse"}}) + "\n").encode()
            )

        tmpdir, sock_path, srv, t = self._start_fake_qmp(handler)
        try:
            client = QmpClient(str(sock_path), timeout=5.0)
            client.connect()
            client.execute("device_del", {"id": "mouse"})
            ev = client.wait_event(
                "DEVICE_DELETED",
                lambda e: e.get("data", {}).get("device") == "mouse",
                deadline=time.monotonic() + 2.0,
            )
            self.assertEqual(ev["data"]["device"], "mouse")
            # Wrong id did not satisfy wait_event and remains queued.
            other = client.wait_event(
                "DEVICE_DELETED",
                lambda e: e.get("data", {}).get("device") == "other",
                deadline=time.monotonic() + 0.5,
            )
            self.assertEqual(other["data"]["device"], "other")
            client.close()
        finally:
            srv.close()
            t.join(timeout=2.0)
            tmpdir.cleanup()

    def test_wrong_id_times_out(self) -> None:
        def handler(conn: socket.socket) -> None:
            self._handshake(conn)
            conn.sendall(
                (json.dumps({"event": "DEVICE_DELETED", "data": {"device": "wrong"}}) + "\n").encode()
            )
            time.sleep(0.5)

        tmpdir, sock_path, srv, t = self._start_fake_qmp(handler)
        try:
            client = QmpClient(str(sock_path), timeout=5.0)
            client.connect()
            with self.assertRaises(TimeoutError):
                client.wait_event(
                    "DEVICE_DELETED",
                    lambda e: e.get("data", {}).get("device") == "kbd",
                    deadline=time.monotonic() + 0.15,
                )
            client.close()
        finally:
            srv.close()
            t.join(timeout=2.0)
            tmpdir.cleanup()

    def test_bounded_64_event_queue(self) -> None:
        def handler(conn: socket.socket) -> None:
            self._handshake(conn)
            buf = b""
            while b"\n" not in buf:
                buf += conn.recv(4096)
            for i in range(70):
                conn.sendall(
                    (json.dumps({"event": "SPAM", "data": {"idx": i}}) + "\n").encode()
                )
            conn.sendall((json.dumps({"return": {}}) + "\n").encode())

        tmpdir, sock_path, srv, t = self._start_fake_qmp(handler)
        try:
            client = QmpClient(str(sock_path), timeout=5.0)
            client.connect()
            client.execute("query-status")
            self.assertEqual(len(client._events), 64)
            # Oldest 6 (0..5) dropped; 6..69 retained.
            self.assertEqual(client._events[0]["data"]["idx"], 6)
            self.assertEqual(client._events[-1]["data"]["idx"], 69)
            client.close()
        finally:
            srv.close()
            t.join(timeout=2.0)
            tmpdir.cleanup()


class TopologyArgvTests(unittest.TestCase):
    """Positive and negative tests for direct/hub QEMU argv and topology checks."""

    def test_direct_argv_contract(self) -> None:
        argv = uh.direct_argv("qemu-system-x86_64", Path("OVMF.fd"), Path("disk.img"), smp=2)
        joined = " ".join(argv)
        self.assertIn("-M q35,i8042=off", joined)
        self.assertIn("ahci,id=ahci", joined)
        self.assertIn("ide-hd,drive=disk,bus=ahci.0", joined)
        self.assertIn("qemu-xhci,id=xhci,p2=4,p3=0", joined)
        self.assertIn("usb-kbd,id=kbd,bus=xhci.0,port=2,usb_version=2", joined)
        self.assertIn("usb-mouse,id=mouse,bus=xhci.0,port=3,usb_version=2", joined)
        self.assertNotIn("usb-tablet", joined)

    def test_hub_argv_contract(self) -> None:
        argv = uh.hub_argv("qemu-system-x86_64", Path("OVMF.fd"), Path("priv.img"), smp=1)
        joined = " ".join(argv)
        self.assertIn("-M q35,i8042=off", joined)
        self.assertIn("qemu-xhci,id=xhci,p2=4,p3=0", joined)
        self.assertIn("usb-hub,bus=xhci.0,port=1", joined)
        self.assertIn("usb-storage,drive=usbdisk,bus=xhci.0,port=1.2,bootindex=0", joined)
        self.assertIn("usb-kbd,id=kbd,bus=xhci.0,port=1.3,usb_version=1", joined)
        self.assertIn("usb-mouse,id=mouse,bus=xhci.0,port=1.4,usb_version=1", joined)
        self.assertNotIn("readonly=on,id=usbdisk", joined)
        self.assertNotIn("id=usbdisk,readonly=on", joined)
        self.assertNotIn("ahci", joined)
        self.assertNotIn("ide-hd", joined)
        self.assertNotIn("virtio-blk", joined)
        self.assertNotIn("usb-tablet", joined)

    def test_off_preserves_legacy_build_qemu_x86(self) -> None:
        a = build_qemu_x86(firmware="OVMF.fd", image="disk.img", smp=2)
        b = build_qemu_x86(firmware="OVMF.fd", image="disk.img", smp=2, usb_input="off")
        self.assertEqual(a, b)
        self.assertNotIn("i8042=off", " ".join(a))

    def test_invalid_usb_input_rejected(self) -> None:
        with self.assertRaises(ValueError):
            build_qemu_x86(firmware="OVMF.fd", image="disk.img", smp=1, usb_input="bogus")
        with self.assertRaises(ValueError):
            build_qemu_x86(
                firmware="OVMF.fd", image="disk.img", smp=1, storage="ahci", usb_input="hub"
            )

    def test_qmp_info_usb_and_guest_topology_validation(self) -> None:
        info_direct = (
            "  Device 0.1, Port 2, Speed 480 Mb/s, Product QEMU USB Keyboard, ID: kbd\n"
            "  Device 0.2, Port 3, Speed 480 Mb/s, Product QEMU USB Mouse, ID: mouse\n"
        )
        serial_direct = (
            "[xhci-hid] bound bdf=00:04.0 root=2 route=0x00000 slot=1 iface=0 dci=3 kind=kbd\n"
            "[xhci-hid] bound bdf=00:04.0 root=3 route=0x00000 slot=2 iface=0 dci=3 kind=mouse\n"
        )
        self.assertTrue(uh.topology_evidence("direct", info_direct, serial_direct))
        # Wrong speed (12 Mb/s instead of 480 Mb/s) for direct must fail
        self.assertFalse(
            uh.topology_evidence("direct", info_direct.replace("480 Mb/s", "12 Mb/s"), serial_direct)
        )
        # Missing mouse ID must fail
        self.assertFalse(
            uh.topology_evidence("direct", info_direct.replace("ID: mouse", "ID: other"), serial_direct)
        )

        info_hub = (
            "  Device 0.1, Port 1, Speed 480 Mb/s, Product QEMU USB Hub\n"
            "  Device 0.2, Port 1.2, Speed 480 Mb/s, Product QEMU USB HARDDRIVE\n"
            "  Device 0.3, Port 1.3, Speed 12 Mb/s, Product QEMU USB Keyboard, ID: kbd\n"
            "  Device 0.4, Port 1.4, Speed 12 Mb/s, Product QEMU USB Mouse, ID: mouse\n"
        )
        serial_hub = (
            "[xhci-hub] ready bdf=00:04.0 root=1 route=0x00000 slot=1 protocol=usb2 ports=8 ttt=0\n"
            "[xhci-msc] disk=usba bdf=00:04.0 slot=2\n"
            "[xhci-hid] bound bdf=00:04.0 root=1 route=0x00003 slot=3 iface=0 dci=3 kind=kbd\n"
            "[xhci-hid] bound bdf=00:04.0 root=1 route=0x00004 slot=4 iface=0 dci=3 kind=mouse\n"
        )
        self.assertTrue(uh.topology_evidence("hub", info_hub, serial_hub))
        # Hub HID at 480 Mb/s instead of 12 Mb/s must fail
        self.assertFalse(
            uh.topology_evidence("hub", info_hub.replace("12 Mb/s", "480 Mb/s"), serial_hub)
        )
        # Missing guest HID bind must fail
        self.assertFalse(
            uh.topology_evidence("hub", info_hub, serial_hub.replace("kind=mouse", "kind=other"))
        )


class EvidenceNegativePositiveTests(unittest.TestCase):
    """Positive and negative tests for lease, raw edges, PTY isolation, shell, detach, and IO trace."""

    def _valid_round1_serial(self, nonce: str, pty_nonce: str) -> str:
        lines = [
            f"USB_HID_INPUT_READY nonce={nonce} gen=1",
            f"KEY_FRAME nonce={nonce} hex=e04b",
            f"KEY_FRAME nonce={nonce} hex=e0cb",
            f"MOUSE_EVENT nonce={nonce} btn=0 dx=12 dy=-3 wheel=0",
            f"MOUSE_EVENT nonce={nonce} btn=1 dx=0 dy=0 wheel=0",
            f"MOUSE_EVENT nonce={nonce} btn=0 dx=0 dy=0 wheel=0",
            f"MOUSE_EVENT nonce={nonce} btn=2 dx=0 dy=0 wheel=0",
            f"MOUSE_EVENT nonce={nonce} btn=0 dx=0 dy=0 wheel=0",
            f"MOUSE_EVENT nonce={nonce} btn=4 dx=0 dy=0 wheel=0",
            f"MOUSE_EVENT nonce={nonce} btn=0 dx=0 dy=0 wheel=0",
        ]
        # Printable pty_nonce + Enter
        for ch_hex in ("1e", "9e", "30", "b0", "1c", "9c"):
            lines.append(f"KEY_FRAME nonce={nonce} hex={ch_hex}")
        lines.append(f"PTY_ISOLATION nonce={nonce} leaked_bytes=0")
        lines.append(f"USB_HID_INPUT_DONE nonce={nonce} leaked_bytes=0")
        return "\n".join(lines) + "\n"

    def test_round1_input_evidence_positive_and_negative(self) -> None:
        nonce = "N1"
        pty_nonce = "ab"
        expected_pty_frames = ["1e", "9e", "30", "b0", "1c", "9c"]
        good = self._valid_round1_serial(nonce, pty_nonce)
        self.assertTrue(uh.round1_input_evidence(good, nonce, expected_pty_frames))

        # Missing lease marker
        self.assertFalse(
            uh.round1_input_evidence(
                good.replace("USB_HID_INPUT_READY", "NO_READY"), nonce, expected_pty_frames
            )
        )
        # Missing break edge e0cb
        self.assertFalse(
            uh.round1_input_evidence(good.replace("hex=e0cb", "hex=e04b"), nonce, expected_pty_frames)
        )
        # PTY leaked bytes > 0
        self.assertFalse(
            uh.round1_input_evidence(
                good.replace("leaked_bytes=0", "leaked_bytes=1"), nonce, expected_pty_frames
            )
        )

    def test_shell_echo_and_ctrl_c_evidence(self) -> None:
        nonce1 = "ECHO_NONCE_1"
        nonce2 = "ALIVE_NONCE_2"
        good_echo = f"# echo {nonce1}\n{nonce1}\n# "
        self.assertTrue(uh.shell_echo_evidence(good_echo, nonce1))
        # Serial only echoes command line without standalone output line -> FAIL
        echo_only = f"# echo {nonce1}\n# "
        self.assertFalse(uh.shell_echo_evidence(echo_only, nonce1))

        good_ctrlc = (
            "# cat /dev/urandom >/dev/null\n"
            "task 5 killed by signal 2 (default)\n"
            "# \n"
            f"# echo {nonce2}\n"
            f"{nonce2}\n"
            "# "
        )
        self.assertTrue(uh.shell_ctrl_c_evidence(good_ctrlc, nonce2))
        # Missing signal 2 -> FAIL
        self.assertFalse(
            uh.shell_ctrl_c_evidence(
                good_ctrlc.replace("killed by signal 2", "exited"), nonce2
            )
        )

    def test_detach_synthetic_release_evidence(self) -> None:
        nonce = "DETACH1"
        good = "\n".join([
            f"USB_HID_INPUT_READY nonce={nonce} gen=2",
            f"KEY_FRAME nonce={nonce} hex=2a",
            f"MOUSE_EVENT nonce={nonce} btn=1 dx=0 dy=0 wheel=0",
            "[xhci-hid] retired bdf=00:04.0 root=2 route=0x00000 slot=1 iface=0 dci=3 kind=kbd reason=disconnect",
            f"KEY_FRAME nonce={nonce} hex=aa",
            "[xhci-hid] retired bdf=00:04.0 root=3 route=0x00000 slot=2 iface=0 dci=3 kind=mouse reason=disconnect",
            f"MOUSE_EVENT nonce={nonce} btn=0 dx=0 dy=0 wheel=0",
            f"USB_HID_INPUT_DONE nonce={nonce} leaked_bytes=0",
        ]) + "\n"
        self.assertTrue(uh.detach_evidence(good, nonce))
        # Missing synthetic Shift release (hex=aa) -> FAIL
        self.assertFalse(uh.detach_evidence(good.replace("hex=aa", "hex=2a"), nonce))
        # Missing synthetic mouse release (btn=0) -> FAIL
        self.assertFalse(uh.detach_evidence(good.replace("btn=0", "btn=1"), nonce))

    def test_concurrent_io_and_trace_cursor_evidence(self) -> None:
        io_nonce = "IO1"
        in_nonce = "IN1"
        good_serial = "\n".join([
            f"IO_BEGIN nonce={io_nonce}",
            f"IO_PROGRESS nonce={io_nonce} iter=0 bytes=4096",
            f"USB_HID_INPUT_READY nonce={in_nonce} gen=1",
            f"IO_PROGRESS nonce={io_nonce} iter=1 bytes=4096",
            f"KEY_FRAME nonce={in_nonce} hex=e04b",
            f"IO_PROGRESS nonce={io_nonce} iter=2 bytes=4096",
            f"IO_END nonce={io_nonce} iters=3",
        ]) + "\n"
        self.assertTrue(uh.concurrent_io_evidence(good_serial, io_nonce, in_nonce))

        # No IO_PROGRESS after guest input receipt -> not bracketed -> FAIL
        not_bracketed = "\n".join([
            f"IO_BEGIN nonce={io_nonce}",
            f"IO_PROGRESS nonce={io_nonce} iter=0 bytes=4096",
            f"IO_END nonce={io_nonce} iters=1",
            f"KEY_FRAME nonce={in_nonce} hex=e04b",
        ]) + "\n"
        self.assertFalse(uh.concurrent_io_evidence(not_bracketed, io_nonce, in_nonce))

        # Trace cursor segmentation: boot trace has WRITE+SYNC, concurrent slice has none -> FAIL
        boot_trace = (
            "scsi_disk_new_request Command: lun=0 tag=0x1 data=0x2a\n"
            "usb_msd_send_status status 0, tag 0x1, len 13\n"
            "scsi_disk_new_request Command: lun=0 tag=0x2 data=0x35\n"
            "usb_msd_send_status status 0, tag 0x2, len 13\n"
        )
        post_trace = (
            "scsi_disk_new_request Command: lun=0 tag=0x3 data=0x2a\n"
            "usb_msd_send_status status 0, tag 0x3, len 13\n"
            "scsi_disk_new_request Command: lun=0 tag=0x4 data=0x35\n"
            "usb_msd_send_status status 0, tag 0x4, len 13\n"
        )
        full = boot_trace + post_trace
        cursor = len(boot_trace.encode("utf-8"))
        slice_after, next_cursor = uh.read_trace_since(full.encode("utf-8"), cursor)
        self.assertTrue(uh.bot_write_sync_trace_evidence(slice_after))
        self.assertEqual(next_cursor, len(full.encode("utf-8")))
        empty_after, _ = uh.read_trace_since(full.encode("utf-8"), next_cursor)
        self.assertFalse(uh.bot_write_sync_trace_evidence(empty_after))

    def test_early_exit_and_image_modification_fail(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            fw = tmp_path / "OVMF.fd"
            disk = tmp_path / "disk.img"
            probe = tmp_path / "probe.elf"
            fw.write_bytes(b"OVMF")
            disk.write_bytes(b"DISK")
            probe.write_bytes(b"ELF")
            log_dir = tmp_path / "logs"

            args = uh.parse_args([
                "--case", "direct",
                "--qemu", "qemu-system-x86_64",
                "--firmware", str(fw),
                "--disk", str(disk),
                "--probe-elf", str(probe),
                "--smp", "1",
                "--timeout", "0.5",
                "--log-dir", str(log_dir),
            ])

            class EarlyExitSession:
                text = ""
                returncode = 1
                def __init__(self, *a, **kw):
                    pass
                def start(self):
                    pass
                def observe(self, t):
                    pass
                def send(self, data):
                    pass
                def stop(self):
                    pass
                def close(self):
                    pass

            with mock.patch.object(uh.ub, "inject_root_probe"), mock.patch.object(
                uh.ub, "read_gpt_info", return_value={"esp_guid": "00000000-0000-0000-0000-000000000000"}
            ):
                rc = uh.run_case(args, session_factory=EarlyExitSession)
            self.assertEqual(rc, 1)

            # Image modification during run must also fail even if session succeeds
            class MutatingSession:
                text = ""
                returncode = 0
                def __init__(self, *a, **kw):
                    pass
                def start(self):
                    disk.write_bytes(b"MODIFIED")
                def observe(self, t):
                    pass
                def send(self, data):
                    pass
                def stop(self):
                    pass
                def close(self):
                    pass

            with mock.patch.object(uh.ub, "inject_root_probe"), mock.patch.object(
                uh.ub, "read_gpt_info", return_value={"esp_guid": "00000000-0000-0000-0000-000000000000"}
            ):
                rc2 = uh.run_case(args, session_factory=MutatingSession)
            self.assertEqual(rc2, 1)
            self.assertIn("source disk image sha256 changed", (log_dir / "verdict.json").read_text())

    def test_proc_devices_hid_ids_and_teardown_evidence(self) -> None:
        pre = """
===PROC_DEVICES_PRE_abc===
dev id=10 name=pci:0000:00:14.0 bus=pci class=none driver=xhci state=bound pm=active err=0 refs=4 opens=0
  dev id=21 name=xhci-hid-kbd bus=usb class=input driver=xhci-hid state=bound pm=active err=0 refs=1 opens=0
  dev id=22 name=xhci-hid-mouse bus=usb class=input driver=xhci-hid state=bound pm=active err=0 refs=1 opens=0
===END_PROC_DEVICES_PRE_abc===
"""
        post = """
===PROC_DEVICES_POST_abc===
dev id=10 name=pci:0000:00:14.0 bus=pci class=none driver=xhci state=bound pm=active err=0 refs=2 opens=0
===END_PROC_DEVICES_POST_abc===
"""
        kbd_id, mouse_id = uh.parse_proc_devices_hid_ids(pre, "abc")
        self.assertEqual(kbd_id, "21")
        self.assertEqual(mouse_id, "22")
        self.assertTrue(uh.verify_proc_devices_teardown(post, "abc", kbd_id, mouse_id))
        # Reject wrong ID, missing baseline, and shell-echo-only input
        self.assertFalse(uh.verify_proc_devices_teardown(pre, "abc", kbd_id, mouse_id))
        with self.assertRaises(ValueError):
            uh.parse_proc_devices_hid_ids("cat /proc/devices\n", "abc")

    def test_proc_devices_blocks_accept_the_guest_serial_framing(self) -> None:
        # The guest serial stream frames the shell output with a bare CR:
        # the END marker is preceded by "\r\n\r", and the shell's own
        # fork trace ("fork: pid=7 returned 18") lands inside the block.
        # The block parse must accept that framing, and the teardown
        # check must not mistake "pid=7 " for the device row "id=7 ".
        pre = (
            "===PROC_DEVICES_PRE_abc===; cat /proc/devices; "
            "echo ===END_PROC_DEVICES_PRE_abc===\r\n"
            "\r===PROC_DEVICES_PRE_abc===\r\n"
            "\rfork: pid=7 returned 13\n\rVersion: 1\r\n\r"
            "dev id=3 name=pci:0000:00:02.0 bus=pci class=none driver=xhci "
            "state=bound pm=active err=0 refs=1 opens=0\r\n"
            "  dev id=7 name=xhci-hid-kbd bus=usb class=input driver=xhci-hid "
            "state=bound pm=active err=0 refs=1 opens=0\r\n"
            "  dev id=8 name=xhci-hid-mouse bus=usb class=input driver=xhci-hid "
            "state=bound pm=active err=0 refs=1 opens=0\r\n"
            "\rfork: pid=7 returned 18\n"
            "\r===END_PROC_DEVICES_PRE_abc===\r\n"
        )
        kbd_id, mouse_id = uh.parse_proc_devices_hid_ids(pre, "abc")
        self.assertEqual(kbd_id, "7")
        self.assertEqual(mouse_id, "8")
        post = (
            "===PROC_DEVICES_POST_abc===\r\n"
            "\rfork: pid=7 returned 19\n\rVersion: 1\r\n\r"
            "dev id=3 name=pci:0000:00:02.0 bus=pci class=none driver=xhci "
            "state=bound pm=active err=0 refs=1 opens=0\r\n"
            "\rfork: pid=7 returned 20\n"
            "\r===END_PROC_DEVICES_POST_abc===\r\n"
        )
        self.assertTrue(uh.verify_proc_devices_teardown(post, "abc", kbd_id, mouse_id))
        # A retired device that is still listed must still be rejected.
        listed = post.replace(
            "dev id=3 name=pci:0000:00:02.0",
            "  dev id=7 name=xhci-hid-kbd bus=usb class=input driver=xhci-hid")
        self.assertFalse(uh.verify_proc_devices_teardown(listed, "abc", kbd_id, mouse_id))


# ==========================================================================
# Merged from qemutests/test_aarch64_pcie.py
# ==========================================================================

import subprocess
import sys
import unittest
from pathlib import Path


_aarch64_pcie___ROOT = Path(__file__).resolve().parents[1]
if str(_aarch64_pcie___ROOT) not in sys.path:
    sys.path.insert(0, str(_aarch64_pcie___ROOT))

from qemutests import aarch64_pcie_test as runner  # noqa: E402


class TestAarch64PcieRunner(unittest.TestCase):
    def test_self_test_function(self) -> None:
        runner.self_test()

    def test_script_mode_self_test_cli(self) -> None:
        res = subprocess.run(
            [sys.executable, str(_aarch64_pcie___ROOT / "qemutests" / "aarch64_pcie_test.py"), "--self-test"],
            cwd=_aarch64_pcie___ROOT,
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(res.returncode, 0, f"stderr:\n{res.stderr}\nstdout:\n{res.stdout}")
        self.assertIn("self-test passed", res.stdout)

    def test_usb_devfs_topology_attaches_xhci_and_hid_devices(self) -> None:
        import argparse

        args = argparse.Namespace(
            qemu="qemu-system-aarch64",
            firmware="QEMU_EFI.fd",
            image="disk.img",
            cpus=1,
            ram_mib=512,
        )
        joined = " ".join(runner.qemu_command(args, "/tmp/virt.dtb", False, usb_devices=True))
        self.assertIn("qemu-xhci,id=xhci", joined)
        self.assertIn("usb-kbd,bus=xhci.0", joined)
        self.assertIn("usb-mouse,bus=xhci.0", joined)

    def test_usb_devfs_checker_rejects_missing_devfs_namespace(self) -> None:
        """The reported symptom (no /dev/usb on aarch64) must fail the checker."""
        failures = runner.check_usb_devfs(
            {
                "ls_usbdev": (1, ""),
                "lsusb": (1, "lsusb: cannot open /dev/usb\n"),
                "lsusb_v": (1, ""),
                "lsusb_s": (1, ""),
            },
            "subsys: init  device-boot ... ok\n",
        )
        self.assertTrue(failures)
        self.assertTrue(any("usb_devfs" in f or "cannot open /dev/usb" in f for f in failures),
                        f"unexpected failures: {failures}")

    def test_proc_devices_inspect_ecam_and_no_ecam(self) -> None:
        ecam_proc = "\n".join([
            "Version: 1",
            "summary buses=4 devices=3 bound=1 failed=0 unbound=2 quarantined=0",
            "root_diag stage=mounted source=firmware-guid candidates=1 disk=hda part=hda2 err=0",
            "dev id=1 name=virtio_blk0 bus=virtio class=block driver=virtio-blk state=bound pm=active err=0 refs=2 opens=0",
            "  res mmio 0x0a003e00..0x0a003fff size=0x200 flags=0x0 name=virtio-mmio",
            "dev id=2 name=pci:0000:00:01.0 bus=pci class=display driver=bochs-display state=bound pm=active err=0 refs=2 opens=0",
            "  res mmio 0x10000000..0x10ffffff size=0x1000000 flags=0x0 name=bar0",
        ])
        self.assertEqual(runner.check_proc_devices_inspect(ecam_proc, expect_ecam=True), [])
        self.assertTrue(runner.check_proc_devices_inspect(ecam_proc.replace("size=0x1000000", "size=0x2000"), expect_ecam=True))
        no_ecam_proc = "\n".join([
            "Version: 1",
            "summary buses=3 devices=1 bound=1 failed=0 unbound=0 quarantined=0",
            "root_diag stage=mounted source=firmware-guid candidates=1 disk=hda part=hda2 err=0",
            "dev id=1 name=virtio_blk0 bus=virtio class=block driver=virtio-blk state=bound pm=active err=0 refs=2 opens=0",
            "  res mmio 0x0a003e00..0x0a003fff size=0x200 flags=0x0 name=virtio-mmio",
        ])
        self.assertEqual(runner.check_proc_devices_inspect(no_ecam_proc, expect_ecam=False), [])
        self.assertTrue(runner.check_proc_devices_inspect(ecam_proc, expect_ecam=False))

    def test_proc_devices_capture_and_negative_cases(self) -> None:
        good_ecam_body = "\n".join([
            "Version: 1",
            "summary buses=4 devices=2 bound=2 failed=0 unbound=0 quarantined=0",
            "root_diag stage=mounted source=firmware-guid candidates=1 disk=hda part=hda2 err=0",
            "dev id=1 name=virtio_blk0 bus=virtio class=block driver=virtio-blk state=bound pm=active err=0 refs=2 opens=0",
            "  res mmio 0x0a003e00..0x0a003fff size=0x200 flags=0x0 name=virtio-mmio",
            "dev id=2 name=pci:0000:00:01.0 bus=pci class=display driver=bochs-display state=bound pm=active err=0 refs=2 opens=0",
            "  res mmio 0x10000000..0x10ffffff size=0x1000000 flags=0x0 name=bar0",
        ])
        good_no_ecam_body = "\n".join([
            "Version: 1",
            "summary buses=3 devices=1 bound=1 failed=0 unbound=0 quarantined=0",
            "root_diag stage=mounted source=firmware-guid candidates=1 disk=hda part=hda2 err=0",
            "dev id=1 name=virtio_blk0 bus=virtio class=block driver=virtio-blk state=bound pm=active err=0 refs=2 opens=0",
            "  res mmio 0x0a003e00..0x0a003fff size=0x200 flags=0x0 name=virtio-mmio",
        ])

        self.assertEqual(runner.check_proc_devices_inspect(good_ecam_body, expect_ecam=True), [])
        self.assertEqual(runner.check_proc_devices_inspect(good_no_ecam_body, expect_ecam=False), [])

        # Wrong root disk
        self.assertTrue(runner.check_proc_devices_inspect(
            good_ecam_body.replace("disk=hda part=hda2", "disk=sda part=sda2"),
            expect_ecam=True))
        # Missing virtio_blk0 device line
        self.assertTrue(runner.check_proc_devices_inspect(
            good_ecam_body.replace(
                "dev id=1 name=virtio_blk0 bus=virtio class=block driver=virtio-blk state=bound pm=active err=0 refs=2 opens=0\n",
                ""),
            expect_ecam=True))
        # Resource moved under another device
        moved_res = "\n".join([
            "Version: 1",
            "summary buses=4 devices=2 bound=2 failed=0 unbound=0 quarantined=0",
            "root_diag stage=mounted source=firmware-guid candidates=1 disk=hda part=hda2 err=0",
            "dev id=1 name=virtio_blk0 bus=virtio class=block driver=virtio-blk state=bound pm=active err=0 refs=2 opens=0",
            "dev id=2 name=pci:0000:00:01.0 bus=pci class=display driver=bochs-display state=bound pm=active err=0 refs=2 opens=0",
            "  res mmio 0x0a003e00..0x0a003fff size=0x200 flags=0x0 name=virtio-mmio",
        ])
        self.assertTrue(runner.check_proc_devices_inspect(moved_res, expect_ecam=True))
        # Wrong MMIO resource size
        self.assertTrue(runner.check_proc_devices_inspect(
            good_ecam_body.replace("0x0a003e00..0x0a003fff size=0x200", "0x0a003e00..0x0a0041ff size=0x400"),
            expect_ecam=True))


if __name__ == "__main__":
    import unittest
    unittest.main()
