"""Consolidated Doom runner/engine notice and monitor runner/host dispatch tests."""

from __future__ import annotations

TEST_MANIFEST = {
    "id": "qemutests.test_doom_and_monitor_runners_suite",
    "layer": "harness",
    "subsystem": "test-framework",
    "scenarios": [
        "test_framework.qemu_runners.unit"
    ],
    "tier": "pr"
}


# ==========================================================================
# Merged from qemutests/test_doom_runner.py
# ==========================================================================

import json
import os
import shutil
import sys
import tempfile
import unittest
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Callable, Dict, List, Optional


_doom_runner__ROOT = Path(__file__).resolve().parents[1]
if str(_doom_runner__ROOT) not in sys.path:
    sys.path.insert(0, str(_doom_runner__ROOT))


@dataclass
class DoomRunner_FakeProcessSession:
    """Mock ProcessSession simulating guest execution and serial output."""
    argv: list
    run_dir: Path
    timeout_s: float
    writable_stdin: bool = False
    initial_text: str = ""
    exit_code: int = 0
    fail_on_start: bool = False
    timeout_triggers: tuple = ()

    def __post_init__(self):
        self._text = self.initial_text
        self._cursor = 0
        self._sent: list[str] = []
        self._returncode: Optional[int] = None
        self.stopped_by_runner = False
        self.timed_out = False
        self._started = False

    @property
    def text(self) -> str:
        return self._text

    @property
    def returncode(self) -> Optional[int]:
        return self._returncode

    def start(self):
        if self.fail_on_start:
            raise RuntimeError("QEMU failed to spawn")
        self._started = True
        # In real ProcessSession, stdout.log is created in run_dir
        (self.run_dir / "stdout.log").write_text(self._text)
        (self.run_dir / "stderr.log").write_text("")

    def send(self, data: bytes):
        decoded = data.decode("utf-8", "replace")
        self._sent.append(decoded)

    def append_text(self, new_text: str):
        self._text += new_text
        (self.run_dir / "stdout.log").write_text(self._text)

    def wait_for(self, predicate: Callable[[str], bool]) -> str:
        candidate = self._text[self._cursor:]
        if predicate(candidate):
            old = self._cursor
            self._cursor = len(self._text)
            return self._text[old:self._cursor]
        for t in self.timeout_triggers:
            if t in self._text:
                self.timed_out = True
                return ""
        self.timed_out = True
        return ""

    def observe(self, seconds: float) -> str:
        old = self._cursor
        self._cursor = len(self._text)
        return self._text[old:self._cursor]

    def stop(self) -> Optional[int]:
        self.stopped_by_runner = True
        self._returncode = self.exit_code
        return self._returncode

    def close(self):
        if self._returncode is None:
            self._returncode = self.exit_code


@dataclass
class FakeQMP:
    """Mock QMP client for screendump and input injection."""
    path: str
    timeout: float = 15.0
    connected: bool = False
    closed: bool = False
    fail_connect: bool = False
    fail_screendump: bool = False
    screendumps: list[str] = field(default_factory=list)
    events: list[list[dict]] = field(default_factory=list)

    def connect(self):
        if self.fail_connect:
            raise RuntimeError("QMP connection failed")
        self.connected = True

    def screendump(self, path: Path):
        if not self.connected:
            raise RuntimeError("QMP not connected")
        if self.fail_screendump:
            raise RuntimeError("QMP screendump failed")
        # Write valid PPM surface (320x200 with non-zero pixels)
        p = Path(path)
        p.parent.mkdir(parents=True, exist_ok=True)
        # 320x200 PPM
        header = b"P6\n320 200\n255\n"
        data = header + (b"\x10\x20\x30" * (320 * 200))
        p.write_bytes(data)
        self.screendumps.append(str(path))
        return None

    def input_events(self, ev_list: list[dict]):
        if not self.connected:
            raise RuntimeError("QMP not connected")
        self.events.append(ev_list)

    def close(self):
        self.closed = True


class DoomRunnerStrictFailureTests(unittest.TestCase):
    """Pin strict failure handling in DoomRunner."""

    def setUp(self):
        self.tmpdir = tempfile.mkdtemp(prefix="os01-doom-test-")
        self.root = Path(self.tmpdir)
        self.img = self.root / "disk.img"
        self.img.write_bytes(b"dummy image content" * 1024)
        self.fw = self.root / "OVMF.fd"
        self.fw.write_bytes(b"dummy fw content" * 1024)
        self.out_dir = self.root / "artifacts"
        self.out_dir.mkdir(parents=True, exist_ok=True)

    def tearDown(self):
        shutil.rmtree(self.tmpdir, ignore_errors=True)

    def test_missing_iwad_fails(self):
        """Runner must fail (rc != 0) when IWAD is missing or cannot be opened."""
        from qemutests.doom_test import DoomRunner

        session = DoomRunner_FakeProcessSession(
            argv=[],
            run_dir=self.out_dir,
            timeout_s=60.0,
            initial_text=(
                "/ # /bin/doom\r\n"
                "W_InitMultipleFiles: no files found\r\n"
                "Error: Game mode indeterminate.\r\n"
                "/ # "
            ),
            exit_code=0,
        )
        qmp = FakeQMP(path="qmp.sock")

        runner = DoomRunner(
            image=self.img,
            firmware=self.fw,
            smp=1,
            timeout=30.0,
            output_dir=self.out_dir,
            session_factory=lambda **kw: session,
            qmp_factory=lambda path: qmp,
        )
        rc = runner.run()
        self.assertNotEqual(rc, 0, "Runner must return non-zero when IWAD is missing")
        summary_file = self.out_dir / "summary.json"
        self.assertTrue(summary_file.exists(), "summary.json must be written")
        summary = json.loads(summary_file.read_text())
        self.assertEqual(summary["status"], "FAIL")
        self.assertTrue(any("iwad" in r.lower() or "ready" in r.lower() for r in summary.get("reasons", [])))

    def test_echo_only_not_ready(self):
        """Shell command echo alone without real guest diag marker must NOT be accepted as ready."""
        from qemutests.doom_test import DoomRunner

        # Simulates shell echoing the command `echo [doom-diag] ...` or wrong nonce
        session = DoomRunner_FakeProcessSession(
            argv=[],
            run_dir=self.out_dir,
            timeout_s=60.0,
            initial_text=(
                "/ # echo '[doom-diag] v=1 nonce=wrongnonce pid=10 seq=1 type=ready'\r\n"
                "[doom-diag] v=1 nonce=wrongnonce pid=10 seq=1 type=ready\r\n"
                "/ # "
            ),
            exit_code=0,
        )
        qmp = FakeQMP(path="qmp.sock")

        runner = DoomRunner(
            image=self.img,
            firmware=self.fw,
            smp=1,
            timeout=30.0,
            output_dir=self.out_dir,
            session_factory=lambda **kw: session,
            qmp_factory=lambda path: qmp,
        )
        rc = runner.run()
        self.assertNotEqual(rc, 0, "Fake echo or wrong nonce marker must not pass as ready")
        summary = json.loads((self.out_dir / "summary.json").read_text())
        self.assertEqual(summary["status"], "FAIL")

    def test_out_of_order_marker(self):
        """Out of order or duplicate diagnostic sequence numbers must cause failure."""
        from qemutests.doom_test import DoomRunner

        runner = DoomRunner(
            image=self.img,
            firmware=self.fw,
            smp=1,
            timeout=30.0,
            output_dir=self.out_dir,
        )
        nonce = runner.nonce

        # seq=2 arrives before seq=1
        session = DoomRunner_FakeProcessSession(
            argv=[],
            run_dir=self.out_dir,
            timeout_s=60.0,
            initial_text=(
                f"[doom-diag] v=1 nonce={nonce} pid=42 seq=2 type=ready\r\n"
                f"[doom-diag] v=1 nonce={nonce} pid=42 seq=1 type=tic gametic=1\r\n"
            ),
            exit_code=0,
        )
        qmp = FakeQMP(path="qmp.sock")

        runner.session_factory = lambda **kw: session
        runner.qmp_factory = lambda path: qmp

        rc = runner.run()
        self.assertNotEqual(rc, 0, "Out of order sequence marker must fail")
        summary = json.loads((self.out_dir / "summary.json").read_text())
        self.assertEqual(summary["status"], "FAIL")
        self.assertTrue(any("seq" in r.lower() or "order" in r.lower() for r in summary.get("reasons", [])))

    def test_screenshot_missing(self):
        """Failure to capture screendump or missing screenshot must cause failure."""
        from qemutests.doom_test import DoomRunner

        runner = DoomRunner(
            image=self.img,
            firmware=self.fw,
            smp=1,
            timeout=30.0,
            output_dir=self.out_dir,
        )
        nonce = runner.nonce

        session = DoomRunner_FakeProcessSession(
            argv=[],
            run_dir=self.out_dir,
            timeout_s=60.0,
            initial_text=(
                f"[doom-diag] v=1 nonce={nonce} pid=42 seq=1 type=ready\r\n"
                f"[doom-diag] v=1 nonce={nonce} pid=42 seq=2 type=exit code=0\r\n"
            ),
            exit_code=0,
        )
        # QMP screendump will fail
        qmp = FakeQMP(path="qmp.sock", fail_screendump=True)

        runner.session_factory = lambda **kw: session
        runner.qmp_factory = lambda path: qmp

        rc = runner.run()
        self.assertNotEqual(rc, 0, "Screenshot capture failure must fail run")
        summary = json.loads((self.out_dir / "summary.json").read_text())
        self.assertEqual(summary["status"], "FAIL")
        self.assertTrue(any("screenshot" in r.lower() or "screendump" in r.lower() for r in summary.get("reasons", [])))

    def test_timeout_keeps_artifacts(self):
        """Timeout must terminate QEMU cleanly, keep log artifacts, and return non-zero."""
        from qemutests.doom_test import DoomRunner

        session = DoomRunner_FakeProcessSession(
            argv=[],
            run_dir=self.out_dir,
            timeout_s=1.0,
            initial_text="booting...\r\n",
            exit_code=0,
            timeout_triggers=("booting",),
        )
        qmp = FakeQMP(path="qmp.sock")

        runner = DoomRunner(
            image=self.img,
            firmware=self.fw,
            smp=1,
            timeout=1.0,
            output_dir=self.out_dir,
            session_factory=lambda **kw: session,
            qmp_factory=lambda path: qmp,
        )
        rc = runner.run()
        self.assertNotEqual(rc, 0, "Timed out run must exit non-zero")
        self.assertTrue(session.stopped_by_runner, "Runner must stop QEMU session on timeout")
        self.assertTrue((self.out_dir / "stdout.log").exists(), "stdout.log must be preserved")
        summary_file = self.out_dir / "summary.json"
        self.assertTrue(summary_file.exists(), "summary.json must be preserved")
        summary = json.loads(summary_file.read_text())
        self.assertEqual(summary["status"], "FAIL")
        self.assertTrue(any("timeout" in r.lower() for r in summary.get("reasons", [])))

    def test_qemu_crash_nonzero(self):
        """QEMU process crashing unexpectedly must fail and record reason."""
        from qemutests.doom_test import DoomRunner

        session = DoomRunner_FakeProcessSession(
            argv=[],
            run_dir=self.out_dir,
            timeout_s=60.0,
            initial_text="Fatal CPU exception\r\n",
            exit_code=1,
        )
        # Force session returncode to simulate immediate crash
        session._returncode = 1
        qmp = FakeQMP(path="qmp.sock")

        runner = DoomRunner(
            image=self.img,
            firmware=self.fw,
            smp=1,
            timeout=30.0,
            output_dir=self.out_dir,
            session_factory=lambda **kw: session,
            qmp_factory=lambda path: qmp,
        )
        rc = runner.run()
        self.assertNotEqual(rc, 0, "QEMU crash must return non-zero")
        summary = json.loads((self.out_dir / "summary.json").read_text())
        self.assertEqual(summary["status"], "FAIL")
        self.assertTrue(any("crash" in r.lower() or "exit" in r.lower() or "code 1" in r.lower() for r in summary.get("reasons", [])))

    def test_clean_run_passes(self):
        """Clean run with proper handshake, sequential records, and screenshot must PASS with rc=0."""
        from qemutests.doom_test import DoomRunner

        runner = DoomRunner(
            image=self.img,
            firmware=self.fw,
            smp=1,
            timeout=30.0,
            output_dir=self.out_dir,
        )
        nonce = runner.nonce

        session = DoomRunner_FakeProcessSession(
            argv=[],
            run_dir=self.out_dir,
            timeout_s=60.0,
            initial_text=(
                "/ # \r\n"
                f"[doom-diag] v=1 nonce={nonce} pid=42 seq=1 type=ready\r\n"
            ),
            exit_code=0,
        )
        qmp = FakeQMP(path="qmp.sock")

        runner.session_factory = lambda **kw: session
        runner.qmp_factory = lambda path: qmp

        rc = runner.run()
        self.assertEqual(rc, 0, "Clean run must return exit code 0")
        summary = json.loads((self.out_dir / "summary.json").read_text())
        self.assertEqual(summary["status"], "PASS")
        self.assertEqual(summary["record_count"], 1)
        self.assertTrue((self.out_dir / "doom_title.ppm").exists())

    def test_incomplete_line_rejected(self):
        """Half-line or truncated record without trailing newline must not be parsed."""
        from qemutests.doom_test import parse_diag_record
        self.assertIsNone(parse_diag_record("[doom-diag] v=1 nonce=123 seq=1"))

    def test_missing_state_evidence_fails(self):
        """A scenario missing required tic or save evidence must FAIL."""
        from qemutests.doom_test import DoomRunner
        runner = DoomRunner(
            image=self.img,
            firmware=self.fw,
            smp=1,
            timeout=30.0,
            output_dir=self.out_dir,
        )
        nonce = runner.nonce
        # Only ready marker is emitted, but scenario requires tic state
        session = DoomRunner_FakeProcessSession(
            argv=[],
            run_dir=self.out_dir,
            timeout_s=60.0,
            initial_text=f"[doom-diag] v=1 nonce={nonce} pid=42 seq=1 type=ready\n",
            exit_code=0,
        )
        qmp = FakeQMP(path="qmp.sock")
        runner.session_factory = lambda **kw: session
        runner.qmp_factory = lambda path: qmp
        # Require tic evidence
        runner.require_tic_evidence = True
        rc = runner.run()
        self.assertNotEqual(rc, 0, "Missing required state evidence must fail")

    def test_normal_build_has_no_diag_or_testctl(self):
        """Normal user build must not install doom_testctl or include diag hooks."""
        from qemutests.test_doom_build_contract import run_make
        r = run_make("DOOM_TEST=0", "-n", "image")
        self.assertEqual(r.returncode, 0)
        self.assertNotIn("doom_testctl.elf", r.stdout)

    def test_normal_diag_normal_rebuild_isolated(self):
        """Rebuilding normal -> diag -> normal uses separate user variant dirs."""
        from qemutests.test_doom_build_contract import run_make
        r_normal1 = run_make("DOOM_TEST=0", "print-user-paths")
        r_diag = run_make("DOOM_TEST=1", "print-user-paths")
        r_normal2 = run_make("DOOM_TEST=0", "print-user-paths")
        if r_diag.returncode == 0 and r_normal1.returncode == 0:
            self.assertIn("doom-diag", r_diag.stdout)
            self.assertNotIn("doom-diag", r_normal1.stdout)
            self.assertNotIn("doom-diag", r_normal2.stdout)

    def test_smp_validation(self):
        """Runner must reject SMP values other than 1 or 2."""
        from qemutests.doom_test import DoomRunner

        for bad_smp in (0, 3, 4, 8, "auto", "1,2"):
            with self.subTest(smp=bad_smp):
                with self.assertRaises((ValueError, SystemExit)):
                    DoomRunner(
                        image=self.img,
                        firmware=self.fw,
                        smp=bad_smp,  # type: ignore
                        output_dir=self.out_dir,
                    )

    def test_validate_ticcmd_up_clearing_success(self):
        from qemutests.doom_test import validate_ticcmd_up
        records = [
            {"type": "tic", "fwd": 25, "x": 100, "y": 200},
            {"type": "tic", "fwd": 25, "x": 110, "y": 200},
            {"type": "tic", "fwd": 0, "x": 115, "y": 200},
        ]
        ok, msg = validate_ticcmd_up(records)
        self.assertTrue(ok, msg)

    def test_validate_ticcmd_up_clearing_fails_if_not_zeroed(self):
        from qemutests.doom_test import validate_ticcmd_up
        records = [
            {"type": "tic", "fwd": 25, "x": 100, "y": 200},
            {"type": "tic", "fwd": 25, "x": 110, "y": 200},
        ]
        ok, msg = validate_ticcmd_up(records)
        self.assertFalse(ok)
        self.assertIn("forwardmove was not zeroed", msg)

    def test_validate_combination_keys_success(self):
        from qemutests.doom_test import validate_combination_keys
        records = [
            {"type": "tic", "buttons": 1, "fwd": 25},
            {"type": "tic", "buttons": 1, "fwd": 0},
            {"type": "tic", "buttons": 0, "fwd": 0},
        ]
        ok, msg = validate_combination_keys(records)
        self.assertTrue(ok, msg)

    def test_validate_combination_keys_fails_premature_clear(self):
        from qemutests.doom_test import validate_combination_keys
        records = [
            {"type": "tic", "buttons": 1, "fwd": 25},
            {"type": "tic", "buttons": 0, "fwd": 0},
        ]
        ok, msg = validate_combination_keys(records)
        self.assertFalse(ok)
        self.assertIn("prematurely cleared buttons", msg)

    def test_validate_save_load_match_success(self):
        from qemutests.doom_test import validate_save_load_match
        s = {"slot": "0", "map": "1", "hp": "100"}
        l = {"slot": "0", "map": "1", "hp": "100"}
        ok, msg = validate_save_load_match(s, l)
        self.assertTrue(ok, msg)

    def test_validate_save_load_mismatch_fails(self):
        from qemutests.doom_test import validate_save_load_match
        s = {"slot": "0", "map": "1", "hp": "100"}
        l = {"slot": "0", "map": "2", "hp": "100"}
        ok, msg = validate_save_load_match(s, l)
        self.assertFalse(ok)
        self.assertIn("Map mismatch", msg)


# ==========================================================================
# Merged from qemutests/test_doom_engine_notice.py
# ==========================================================================

import hashlib
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


_doom_engine_notice__ROOT = Path(__file__).resolve().parents[1]
PINNED_REVISION = "e257a09527062bfb986b6e5e0780839b6cbd5b71"
EXPECTED_PATCHES = [
    "0001-os01-no-zenity.patch",
    "0002-os01-quit.patch",
    "0003-os01-config.patch",
    "0004-os01-input-budget.patch",
    "0005-os01-test-observe.patch",
]


class DoomEngineNoticeTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.base = Path(self.tmp.name)
        self.build_dir = self.base / "build"
        self.pkg_root = self.base / "pkg" / "packages"
        self.stage = self.pkg_root / "doomgeneric" / "doomgeneric-dev"
        self.stamp = self.base / "pkg" / "stamps" / "doomgeneric.stamp"
        self.stamp.parent.mkdir(parents=True)
        self.stamp.write_text("materialized\n")

    def _write_patches_txt(self, doc_dir: Path, patches: dict[str, bytes]) -> None:
        lines = [
            "OS01 Doomgeneric Applied Patches (in application order):",
            "Order Filename                            SHA256",
        ]
        for index, name in enumerate(EXPECTED_PATCHES, start=1):
            sha = hashlib.sha256(patches[name]).hexdigest()
            lines.append(f"{index:02d}    {name:<36}{sha}")
        (doc_dir / "PATCHES.txt").write_text("\n".join(lines) + "\n")

    def _create_stage(self, patches: dict[str, bytes] | None = None) -> None:
        if self.stage.exists():
            shutil.rmtree(self.stage)
        doc = self.stage / "usr" / "share" / "doc" / "doom"
        lic = self.stage / "usr" / "share" / "licenses" / "doom"
        (doc / "patches").mkdir(parents=True)
        lic.mkdir(parents=True)
        (lic / "LICENSE").write_text("GPL-2.0 fake license text\n")
        (doc / "SOURCE.txt").write_text(
            "Package: doomgeneric (OS01 port)\n"
            "Upstream Repository: https://github.com/ozkl/doomgeneric\n"
            f"Pinned Revision: {PINNED_REVISION}\n"
        )
        if patches is None:
            patches = {name: f"patch {name}\n".encode() for name in EXPECTED_PATCHES}
        self.patches = patches
        for name in EXPECTED_PATCHES:
            (doc / "patches" / name).write_bytes(patches[name])
        self._write_patches_txt(doc, patches)

    def _write_wrapper(self) -> Path:
        wrapper = self.base / "notice.mk"
        wrapper.write_text(f"""
OS01_ROOT := {_doom_engine_notice__ROOT}
PROFILE := x86_64-clang
PROFILE_CAPABILITIES := rootfs
BUILD_DIR := {self.build_dir}
PKG_PKG_ROOT := {self.pkg_root}
PKG_STAMP_DIR := {self.stamp.parent}
USER_ARTIFACT_DIR := {self.base}/artifacts
KERNEL_ARTIFACT := {self.base}/kernel.bin
INITTAB_FILE := {_doom_engine_notice__ROOT}/config/inittab
IMAGE_VARIANT := notice-test
DOOM_ASSET_COUNT := 0
include {_doom_engine_notice__ROOT}/mk/components/image.mk
""")
        return wrapper

    def _run_notice(self, *, check: bool = True) -> subprocess.CompletedProcess[str]:
        wrapper = self._write_wrapper()
        target = self.build_dir / "doom-notice" / ".doom_notice.stamp"
        res = subprocess.run(
            ["make", "--no-print-directory", "-f", str(wrapper), str(target)],
            cwd=_doom_engine_notice__ROOT,
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        if check and res.returncode != 0:
            raise AssertionError(
                f"notice build failed (exit {res.returncode}):\n{res.stdout}\n{res.stderr}"
            )
        return res

    def test_notice_records_commit_and_patch_order(self):
        """The notice rule copies the materialized stage's license and provenance verbatim."""
        self._create_stage()
        self._run_notice()

        notice = self.build_dir / "doom-notice"
        license_out = notice / "LICENSE"
        source_out = notice / "SOURCE.txt"
        patches_out = notice / "PATCHES.txt"
        patches_sub = notice / "patches"
        staged = self.stage / "usr" / "share" / "doc" / "doom"

        self.assertTrue(license_out.is_file())
        self.assertTrue(source_out.is_file())
        self.assertTrue(patches_out.is_file())
        self.assertTrue(patches_sub.is_dir())
        self.assertEqual(
            license_out.read_bytes(),
            (self.stage / "usr" / "share" / "licenses" / "doom" / "LICENSE").read_bytes(),
        )
        source_text = source_out.read_text()
        self.assertIn(PINNED_REVISION, source_text)
        self.assertIn("doomgeneric", source_text)

        patches_text = patches_out.read_text()
        pos = -1
        for patch_name in EXPECTED_PATCHES:
            patch_file = staged / "patches" / patch_name
            self.assertTrue(patch_file.is_file())
            sha256 = hashlib.sha256(patch_file.read_bytes()).hexdigest()
            new_pos = patches_text.find(patch_name)
            self.assertGreater(new_pos, pos, f"{patch_name} not in expected order in PATCHES.txt")
            pos = new_pos
            self.assertIn(sha256, patches_text)
            staged_patch = patches_sub / patch_name
            self.assertTrue(staged_patch.is_file())
            self.assertEqual(staged_patch.read_bytes(), patch_file.read_bytes())

    def test_missing_engine_material_fails(self):
        """Missing LICENSE, SOURCE, PATCHES or patches fails without publishing the stamp."""
        target = self.build_dir / "doom-notice" / ".doom_notice.stamp"

        self._create_stage()
        (self.stage / "usr" / "share" / "licenses" / "doom" / "LICENSE").unlink()
        res = self._run_notice(check=False)
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("missing doomgeneric LICENSE", res.stdout + res.stderr)
        self.assertFalse(target.exists())

        self._create_stage()
        (self.stage / "usr" / "share" / "doc" / "doom" / "PATCHES.txt").unlink()
        res = self._run_notice(check=False)
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("missing doomgeneric PATCHES.txt", res.stdout + res.stderr)
        self.assertFalse(target.exists())

        self._create_stage()
        shutil.rmtree(self.stage / "usr" / "share" / "doc" / "doom" / "patches")
        res = self._run_notice(check=False)
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("missing doomgeneric patches", res.stdout + res.stderr)
        self.assertFalse(target.exists())

    def test_patch_same_path_rekeys_notice(self):
        """Updating a patch in the stage and re-keying the stamp recopies the notice."""
        self._create_stage()
        self._run_notice()
        notice = self.build_dir / "doom-notice"
        orig_patches_text = (notice / "PATCHES.txt").read_text()
        orig_patch = (notice / "patches" / "0005-os01-test-observe.patch").read_bytes()

        updated = self.patches["0005-os01-test-observe.patch"] + b"\n# modified test comment\n"
        self._create_stage({**self.patches, "0005-os01-test-observe.patch": updated})
        new_sha = hashlib.sha256(updated).hexdigest()
        notice_stamp = notice / ".doom_notice.stamp"
        stamp_ns = self.stamp.stat().st_mtime_ns
        target_ns = notice_stamp.stat().st_mtime_ns
        later = max(stamp_ns, target_ns) + 2_000_000_000
        os.utime(self.stamp, ns=(later, later))

        self._run_notice()
        new_patches_text = (notice / "PATCHES.txt").read_text()
        self.assertNotEqual(orig_patches_text, new_patches_text)
        self.assertIn(new_sha, new_patches_text)
        self.assertEqual(
            (notice / "patches" / "0005-os01-test-observe.patch").read_bytes(),
            updated,
        )
        self.assertNotEqual(
            (notice / "patches" / "0005-os01-test-observe.patch").read_bytes(),
            orig_patch,
        )

    def test_engine_notice_without_wad(self):
        """Check rootfs integration: when doom is in ROOTFS_USER_PROGRAMS without WAD, license files are present."""
        wrapper = self.base / "rootfs_check.mk"
        wrapper.write_text(f"""
OS01_ROOT := {_doom_engine_notice__ROOT}
PROFILE := x86_64-clang
USER_PROGRAMS := doom hello
USER_ARTIFACT_DIR := {self.base}/artifacts
KERNEL_ARTIFACT := {self.base}/kernel.bin
INITTAB_FILE := {_doom_engine_notice__ROOT}/config/inittab
BUILD_DIR := {self.base}/build
DOOM_ASSET_COUNT := 0
include {_doom_engine_notice__ROOT}/config/rootfs.mk
.PHONY: check
check:
	@echo "FILES=$(ROOTFS_FILES)"
""")
        res = subprocess.run(
            ["make", "-f", str(wrapper), "check"],
            cwd=_doom_engine_notice__ROOT,
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        self.assertEqual(res.returncode, 0, res.stderr)
        stdout = res.stdout

        self.assertIn("/usr/share/licenses/doom/LICENSE=", stdout)
        self.assertIn("/usr/share/doc/doom/SOURCE.txt=", stdout)
        self.assertIn("/usr/share/doc/doom/PATCHES.txt=", stdout)
        self.assertIn("/usr/share/doc/doom/patches/0001-os01-no-zenity.patch=", stdout)
        self.assertIn("/usr/share/doc/doom/patches/0005-os01-test-observe.patch=", stdout)
        self.assertNotIn("/usr/share/games/doom/iwad.wad=", stdout)


# ==========================================================================
# Merged from qemutests/test_monitor_runner.py
# ==========================================================================

import unittest

from qemutests import monitor_test as mt



# ── transcript builders ───────────────────────────────────────────────


def _cpufreq_dump(cpu_lines: list[str], size: int = 16576) -> str:
    return (
        "CPFREQ_BEGIN\n"
        f"-r--r--r--    1     {size} /proc/cpufreq\n"
        "CPFREQ_MID\n"
        "Version: 1\n"
        "SampleNs: 123456789\n"
        "Backend: x86_aperf\n"
        "TscInvariant: 0\n"
        "Arat: 0\n"
        f"CpuCount: {len(cpu_lines)}\n"
        + "".join(line + "\n" for line in cpu_lines)
        + "CPFREQ_END\n"
    )


def _cpu_line_x86(cpu_id: int = 0, reason: str = "hypervisor") -> str:
    return (
        f"cpu{cpu_id}:\tonline=1 state=unsupported reason={reason} "
        "source=x86_aperf cpc_space=none cur_khz=0 base_khz=3000000 "
        "min_khz=0 max_khz=0 sampled_ns=123456000"
    )


_CPUFREQ_X86 = _cpufreq_dump([_cpu_line_x86(0)])


def _guest_results(snapshot=(7, 0), churn=(3, 0), pty=(6, 0), rss=(6, 0)):
    out = []
    for mode, (p, f) in (("snapshot", snapshot), ("churn", churn),
                         ("pty", pty), ("rss", rss)):
        out.append(f"[MONITOR TEST] RESULT: mode={mode} pass={p} fail={f}")
    return "\n".join(out) + "\n" + _CPUFREQ_X86


def _frame(total="55.0%", nproc_rows=1, spin="100.0%",
           cpus=(("100.0%", False), ("9.0%", False)),
           temp="Temp: unsupported"):
    lines = ["OS01 monitor", f"CPU total: {total}"]
    for i, (v, offline) in enumerate(cpus):
        suffix = " (offline)" if offline else ""
        lines.append(f"CPU{i}: {v}{suffix}")
    lines += ["PMM 占用: 40.0 MiB / 504.0 MiB (7.9%)", temp,
              "CPU hist: ++", "  PID    CPU%     RSS  S  NAME"]
    if spin is not None:
        lines.append(f"     4 {spin}    256K  R  test_monitor")
    lines.append("     2  27.0%    1.5M  S  terminal")
    return "\n".join(lines) + "\n"


def _dual_pass(spin="100.0%", totals=None):
    totals = totals or ["--", "57.5%", "53.5%", "55.0%", "55.0%",
                        "55.0%", "55.0%", "55.0%"]
    txt = _guest_results()
    txt += "MONITOR HEADLESS Q OK\nMONITOR HEADLESS C OK\n"
    txt += "[MONITOR SPIN] pid=4 cpu=1 epoch=1 start\n"
    txt += "[MONITOR SPIN] pid=4 cpu=1 epoch=1 exit migrated=0\n"
    for t in totals:
        txt += _frame(total=t, spin=spin)
    txt += "MONITOR SHELL ALIVE\n"
    return txt


# ── frame parsing ─────────────────────────────────────────────────────


class ParseFramesTests(unittest.TestCase):
    def test_single_frame_fields(self):
        frames = mt.parse_frames(_frame(total="55.0%", spin="99.5%"))
        self.assertEqual(len(frames), 1)
        f = frames[0]
        self.assertEqual(f.total_10000, 5500)
        self.assertEqual(f.cpus, {0: 10000, 1: 900})
        self.assertTrue(f.temp_unsupported)
        self.assertEqual(f.procs["test_monitor"], 9950)
        self.assertEqual(f.proc_rss[4], "256K")
        self.assertEqual(f.proc_rss_by_name["terminal"], "1.5M")
        self.assertEqual(f.ncpu_rows, 2)

    def test_proc_rss_special_tokens_and_legacy_4col(self):
        text = ("OS01 monitor\n"
                "  PID    CPU%     RSS  S  NAME\n"
                "     1    0.0%      --  S  init\n"
                "     2    0.0%       0  Z  zombie\n"
                "     3   10.0%  S  legacy\n")
        frames = mt.parse_frames(text)
        self.assertEqual(len(frames), 1)
        f = frames[0]
        self.assertEqual(f.proc_rss[1], "--")
        self.assertEqual(f.proc_rss[2], "0")
        self.assertIsNone(f.proc_rss[3])
        self.assertEqual(f.procs["legacy"], 1000)

    def test_baseline_round_is_invalid(self):
        frames = mt.parse_frames(_frame(total="--"))
        self.assertIsNone(frames[0].total_10000)

    def test_pct_rounding(self):
        self.assertEqual(mt._pct_to_10000("33.3%"), 3330)
        self.assertIsNone(mt._pct_to_10000("--"))
        self.assertIsNone(mt._pct_to_10000("bogus"))

    def test_torn_header_recovers_the_frame(self):
        """A diagnostic record spliced into the header must not cost a frame.

        The console is a shared serial line.  A writer that emits a line
        in several writes can be torn in half by a concurrent diagnostic
        ("[term-present]" / "[term-probe]"), which is how "OS01 monitor"
        used to arrive as "OS01 mo" + "nitor".  The runner must not lose
        the frame over a torn line.
        """
        text = ("OS01 mo[term-present] version=1 begin_ns=1 end_ns=2 "
                "rect_calls=6\r\n"
                "nitor\n"
                "CPU total: 55.0%\n")
        frames = mt.parse_frames(text)
        self.assertEqual(len(frames), 1)
        self.assertEqual(frames[0].total_10000, 5500)

    def test_diagnostic_between_lines_keeps_the_frame(self):
        """A diagnostic record between two lines of a frame is ignored."""
        text = ("OS01 monitor\n"
                "[term-present] version=1 begin_ns=1 end_ns=2 "
                "rect_calls=6\r\n"
                "CPU total: 55.0%\n")
        frames = mt.parse_frames(text)
        self.assertEqual(len(frames), 1)
        self.assertEqual(frames[0].total_10000, 5500)

    def test_monitor_spin_lines_are_not_stripped(self):
        """The monitor's own [MONITOR SPIN] records must survive the strip.

        The strip is scoped to the terminal's diagnostic records; the
        monitor's spin/epoch lines are parsed separately and count
        towards the dual-core ownership check.
        """
        text = ("OS01 monitor\n"
                "CPU total: 55.0%\n"
                "[MONITOR SPIN] cpu=0 epoch=3\n")
        stripped = mt._strip_diagnostics(text)
        self.assertIn("[MONITOR SPIN]", stripped)
        self.assertEqual(stripped, text)
        frames = mt.parse_frames(text)
        self.assertEqual(len(frames), 1)
        self.assertEqual(mt.count_epoch_lines(text), 1)

        # The strip is scoped to the terminal's diagnostic records: both
        # record shapes the terminal protocol defines are removed whole,
        # so a torn frame can never come back through them.
        for record in ('[term-present] version=1 begin_ns=1 end_ns=2\r\n',
                       '[term-probe] wakes/s=7 presents/s=2\r\n'):
            self.assertEqual(mt._strip_diagnostics(record), "", record)


# ── empty / missing / guest-failure gates ─────────────────────────────


class GateTests(unittest.TestCase):
    def test_empty_log_rejected(self):
        for cpus in (1, 2, 8):
            rs = mt.evaluate_transcript(cpus, "")
            self.assertTrue(rs, f"{cpus}: empty log must fail")
            self.assertIn("empty transcript", rs[0])

    def test_missing_frames_rejected(self):
        # guest results present but NO monitor frame at all.
        txt = _guest_results() + "MONITOR SHELL ALIVE\n"
        self.assertTrue(mt.evaluate_transcript(1, txt))
        self.assertTrue(mt.evaluate_transcript(8, txt))

    def test_guest_failure_rejected(self):
        txt = _guest_results(snapshot=(6, 1)) + _frame() + "MONITOR SHELL ALIVE\n"
        rs = mt.evaluate_transcript(1, txt)
        self.assertTrue(any("snapshot" in r and "1 check" in r for r in rs))

    def test_guest_result_missing_rejected(self):
        txt = _frame() + "MONITOR SHELL ALIVE\n"  # no guest RESULT lines
        rs = mt.evaluate_transcript(1, txt)
        self.assertTrue(any("no RESULT" in r for r in rs))

    def test_missing_shell_marker_rejected(self):
        txt = _guest_results() + _frame() + _frame()
        rs = mt.evaluate_transcript(1, txt)
        self.assertTrue(any("survive" in r for r in rs))

    def test_thermal_unsupported_enforced(self):
        txt = _guest_results() + _frame(temp="Temp: CPU0 Core Temp 42.0'C") \
            + "MONITOR SHELL ALIVE\n"
        rs = mt.evaluate_transcript(1, txt)
        self.assertTrue(any("unsupported" in r for r in rs))

    def test_cpufreq_gate_enforced(self):
        good = _guest_results() + _frame() + _frame() + "MONITOR SHELL ALIVE\n"
        self.assertEqual(mt.evaluate_transcript(1, good), [])

        cases = [
            ("missing markers", good.replace(_CPUFREQ_X86, ""), "CPFREQ_END"),
            ("wrong reason",
             good.replace("reason=hypervisor", "reason=backend_unavailable"),
             "reason=backend_unavailable"),
            ("st_size too small",
             good.replace("16576 /proc/cpufreq", "10 /proc/cpufreq"),
             "st_size"),
            ("cpu count mismatch",
             good.replace("CpuCount: 1", "CpuCount: 2"),
             "CpuCount"),
        ]
        for name, txt, needle in cases:
            with self.subTest(case=name):
                rs = mt.evaluate_transcript(1, txt)
                self.assertTrue(rs, name)
                self.assertTrue(any(needle in r for r in rs), rs)

    def test_fatal_diagnostics_rejected(self):
        for marker in ("[lockdep] VIOLATION cycle", "[kernel panic] boom"):
            with self.subTest(marker=marker):
                good = _guest_results() + _frame() + _frame() \
                    + "MONITOR SHELL ALIVE\n" + marker + "\n"
                rs = mt.evaluate_transcript(1, good)
                self.assertTrue(any("fatal diagnostic" in r for r in rs), rs)


# ── dual-core tolerance gate ──────────────────────────────────────────


class DualCoreTests(unittest.TestCase):
    def test_pass_within_tolerance(self):
        self.assertEqual(mt.evaluate_transcript(2, _dual_pass()), [])

    def test_dual_core_gates_reject(self):
        """Every dual-core tolerance gate must reject its bad transcript.

        One subTest per rejected transcript:

        * ``fail_over_tolerance`` — a sample outside the tolerance
          window;
        * ``fail_too_few_valid_samples`` — only two valid samples;
        * ``fail_spin_below_80`` — the spin process stays below 80%.
        """
        cases = [
            ("fail_over_tolerance",
             {"totals": ["--"] + ["75.0%"] * 5}, "tolerance"),
            ("fail_too_few_valid_samples",
             {"totals": ["--", "55.0%", "55.0%"]}, "valid sample"),
            ("fail_spin_below_80",
             {"spin": "50.0%"}, "spin process only"),
        ]
        for name, kwargs, needle in cases:
            with self.subTest(case=name):
                bad = _dual_pass(**kwargs)
                rs = mt.evaluate_transcript(2, bad)
                self.assertTrue(any(needle in r for r in rs))


# ── 8-core coverage gate ──────────────────────────────────────────────


class EightCoreTests(unittest.TestCase):
    def _eight(self, all_valid=True):
        cpus = tuple((f"{(i*5)%100}.0%", False) for i in range(8)) \
            if all_valid else tuple(
                [("100.0%", False)] + [("--", False)] * 7)
        txt = _guest_results()
        for _ in range(3):
            txt += _frame(total="12.5%", cpus=cpus)
        txt += "MONITOR SHELL ALIVE\n"
        return txt

    def test_all_cpus_valid_passes(self):
        self.assertEqual(mt.evaluate_transcript(8, self._eight(True)), [])

    def test_offline_cpu_rejected(self):
        rs = mt.evaluate_transcript(8, self._eight(False))
        self.assertTrue(any("valid increments" in r for r in rs))


# ── QEMU driver: fake session, timeout, missing matrix entry ──────────


class MonitorRunner_FakeProcessSession:
    """Minimal ProcessSession stand-in driven by a command→output program."""

    def __init__(self, argv, run_dir, timeout_s, *, writable_stdin,
                 program=None, initial="# ", timeout_on=None):
        self._argv = list(argv)
        self._text = initial or ""
        self._cursor = 0
        self._program = program or {}
        self._timeout_on = timeout_on or ()
        self._timeout_s = timeout_s
        self.timed_out = False
        self.stopped_by_runner = False
        self.returncode = None
        self.sent = []

    @property
    def text(self):
        return self._text

    @property
    def argv(self):
        return list(self._argv)

    def start(self):
        return None

    def send(self, data):
        line = data.decode("utf-8", "replace")
        self.sent.append(line)
        for key, out in self._program.items():
            if key in line:
                self._text += out
                return

    def wait_for(self, predicate):
        candidate = self._text[self._cursor:]
        if predicate(candidate):
            old = self._cursor
            self._cursor = len(self._text)
            return self._text[old:self._cursor]
        # any outstanding timeout trigger?
        for t in self._timeout_on:
            if t in self._text:
                self.timed_out = True
                return ""
        self.timed_out = True
        return ""

    def observe(self, seconds):
        old = self._cursor
        self._cursor = len(self._text)
        return self._text[old:self._cursor]

    def close(self):
        return None


class RunnerDriverTests(unittest.TestCase):
    def _full_program(self, nframes=4, marker=True):
        prog = {
            "test_monitor snapshot":
                "[MONITOR TEST] RESULT: mode=snapshot pass=7 fail=0\n",
            "test_monitor churn":
                "[MONITOR TEST] RESULT: mode=churn pass=3 fail=0\n",
            "test_monitor pty":
                "[MONITOR TEST] RESULT: mode=pty pass=6 fail=0\n",
            "test_monitor rss":
                "[MONITOR TEST] RESULT: mode=rss pass=6 fail=0\n",
            "monitor --samples": "".join(
                _frame() for _ in range(nframes)),
            "ls -l /proc/cpufreq": _CPUFREQ_X86,
        }
        if marker:
            prog["echo MONITOR SHELL ALIVE"] = "MONITOR SHELL ALIVE\n"
        return prog

    def _factory(self, program, timeout_on=()):
        def make(argv, run_dir, timeout_s, *, writable_stdin):
            return MonitorRunner_FakeProcessSession(argv, run_dir, timeout_s,
                                      writable_stdin=writable_stdin,
                                      program=program, timeout_on=timeout_on)
        return make

    def test_single_core_transcript_passes(self):
        r = mt.MonitorCaseRunner(
            1, "img", "fw", lambda *a: None,
            session_factory=self._factory(self._full_program()))
        text = r.collect()
        self.assertEqual(mt.evaluate_transcript(1, text), [])

    def test_timeout_is_reported(self):
        # The program never produces the snapshot RESULT → wait_for times out.
        prog = self._full_program()
        del prog["test_monitor snapshot"]
        r = mt.MonitorCaseRunner(
            1, "img", "fw", lambda *a: None,
            session_factory=self._factory(prog))
        with self.assertRaises(TimeoutError):
            r.collect()

    def test_run_matrix_reports_run_error_on_timeout(self):
        prog = self._full_program()
        del prog["test_monitor snapshot"]
        ok, reasons = mt.run_matrix(
            "img", "fw", log=lambda *a: None,
            session_factory=self._factory(prog), cpus=[1])
        self.assertFalse(ok)
        self.assertTrue(any("run error" in r for r in reasons[1]))

    def test_missing_matrix_entry_fails(self):
        # Only 1- and 2-core run: 8-core is missing from the matrix.
        def factory(argv, run_dir, timeout_s, *, writable_stdin):
            ncpu = argv[argv.index("-smp") + 1]
            # dual-core uses the same frames; emulate enough frames.
            prog = self._full_program(nframes=8)
            return MonitorRunner_FakeProcessSession(argv, run_dir, timeout_s,
                                      writable_stdin=writable_stdin,
                                      program=prog)
        ok, reasons = mt.run_matrix("img", "fw", log=lambda *a: None,
                                    session_factory=factory, cpus=[1, 2])
        self.assertFalse(ok)
        self.assertIn(8, reasons)
        self.assertTrue(any("missing" in r for r in reasons[8]))


# ==========================================================================
# Merged from qemutests/test_monitor_host_dispatch.py
# ==========================================================================

import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


_monitor_host_dispatch__ROOT = Path(__file__).resolve().parents[1]
CASES = ('file', 'accounting', 'pmm', 'procfs', 'collect', 'model', 'render')


class MonitorHostDispatchTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='monitor-dispatch-')
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.calls = self.root / 'calls.jsonl'
        self.probe = self.root / 'make-probe'
        self.probe.write_text(
            '#!/usr/bin/env python3\n'
            'import json, sys\n'
            f'with open({str(self.calls)!r}, "a") as stream:\n'
            '    stream.write(json.dumps(sys.argv[1:]) + "\\n")\n'
            'print("SUBMAKE_PROBE")\n')
        self.probe.chmod(0o755)

    def make(self, profile='x86_64-clang', case=None, flags=(),
             target='test-monitor-host'):
        self.calls.unlink(missing_ok=True)
        # A parent make exports command-line variants as environment too;
        # keep each profile probe independent of the invoking build flags.
        env = {k: os.environ[k] for k in ('PATH', 'HOME', 'TMPDIR')
               if k in os.environ}
        command = ['make', '--no-print-directory', *flags,
                   f'PROFILE={profile}', f'MAKE={self.probe}', target]
        if case is not None:
            command.append(f'CASE={case}')
        result = subprocess.run(command, cwd=_monitor_host_dispatch__ROOT, env=env, text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                timeout=20)
        calls = [json.loads(line) for line in self.calls.read_text().splitlines()] \
            if self.calls.exists() else []
        return result, calls

    def assert_rejected_without_submake(self, result, calls, diagnostic):
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn(diagnostic, result.stdout)
        self.assertEqual(calls, [], result.stdout)
        self.assertNotIn('SUBMAKE_PROBE', result.stdout)
        self.assertNotIn('No rule to make target', result.stdout)

    def test_unknown_case_fails_before_recursive_make(self):
        for flags in ((), ('-n',), ('-j4',)):
            for case in ('unknown', '%', 'all', 'file model', 'file unknown'):
                with self.subTest(flags=flags, case=case):
                    result, calls = self.make(case=case, flags=flags)
                    self.assert_rejected_without_submake(
                        result, calls, f"unknown CASE='{case}'")
                    for valid in CASES:
                        self.assertIn(valid, result.stdout)

    def test_each_valid_case_dispatches_once(self):
        for flags in ((), ('-n',)):
            for case in CASES:
                with self.subTest(flags=flags, case=case):
                    result, calls = self.make(case=case, flags=flags)
                    self.assertEqual(result.returncode, 0, result.stdout)
                    self.assertEqual(len(calls), 1, result.stdout)
                    self.assertIn(f'test-monitor-{case}', calls[0])
                    self.assertIn('hosttests', calls[0])
                    self.assertIn('PROFILE=x86_64-clang', calls[0])

    def test_default_runs_exact_registered_group(self):
        for case in (None, '', '   '):
            for flags in ((), ('-j4',)):
                with self.subTest(case=case, flags=flags):
                    result, calls = self.make(case=case, flags=flags)
                    self.assertEqual(result.returncode, 0, result.stdout)
                    self.assertEqual(len(calls), len(CASES), result.stdout)
                    targets = [arg for call in calls for arg in call
                               if arg.startswith('test-monitor-')]
                    self.assertCountEqual(targets,
                                          [f'test-monitor-{c}' for c in CASES])

    def test_other_goal_is_not_rejected_for_its_case(self):
        result, calls = self.make(case='unrelated', target='print-run-paths')
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn('firmware=', result.stdout)
        self.assertEqual(calls, [])


if __name__ == "__main__":
    import unittest
    unittest.main()
