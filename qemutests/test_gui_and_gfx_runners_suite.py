"""Consolidated GUI desktop/input, GFX runner, and framebuffer pixel verify dimension tests."""

from __future__ import annotations

TEST_MANIFEST = {
    "id": "qemutests.test_gui_and_gfx_runners_suite",
    "layer": "harness",
    "subsystem": "test-framework",
    "scenarios": [
        "test_framework.qemu_runners.unit"
    ],
    "tier": "pr"
}


# ==========================================================================
# Merged from qemutests/test_gui_desktop_runner.py
# ==========================================================================

import json
import re
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path


_gui_desktop_runner__ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(_gui_desktop_runner__ROOT))

from qemutests import gui_desktop_test
from qemutests.gui_desktop_test import (  # noqa: E402
    DesktopCaseRunner,
    _ACTIVE_RUNNERS,
    _kill_active_runners,
    cursor_visible,
    run_matrix,
)
from qemutests.gui_test import Surface  # noqa: E402
from qemutests.harness.process import ProcessSession  # noqa: E402


def _proc_state(pid: int) -> str:
    """The process state from /proc: "" when the pid is gone, "Z" when
    it is a zombie (dead, but not yet reaped)."""
    try:
        data = Path(f"/proc/{pid}/stat").read_text(encoding="utf-8")
    except OSError:
        return ""
    # The comm field may contain spaces and parentheses: skip past the
    # last ')' before reading the state character.
    tail = data.rsplit(")", 1)[-1].split()
    return tail[0] if tail else ""


def _alive(pid: int) -> bool:
    """True while the pid is a live (non-zombie) process."""
    state = _proc_state(pid)
    return state not in ("", "Z")


def _wait_gone(pid: int, timeout: float = 10.0) -> bool:
    """Wait until the pid is dead (or a zombie)."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if not _alive(pid):
            return True
        time.sleep(0.05)
    return not _alive(pid)


class OnlyCloseSession:
    """A session that exposes ONLY the real teardown method.

    It deliberately has NO ``cleanup()``: that was the historical bug —
    the runner called a method that does not exist and the ``except:
    pass`` around it hid the AttributeError.  Any other method name now
    fails loudly instead of leaving a live QEMU behind.
    """

    def __init__(self) -> None:
        self.closed = False

    def close(self) -> None:
        self.closed = True


class ExplodingSession:
    """A session whose ``start()`` fails, like a bad QEMU path."""

    def __init__(self, *args, **kwargs) -> None:
        self.closed = False

    def start(self) -> None:
        raise RuntimeError("simulated QEMU launch failure")

    def close(self) -> None:
        self.closed = True


class CursorVisibilityTests(unittest.TestCase):
    """``cursor_visible()`` is a pure pixel predicate — pin it directly.

    The gate looks at the 16x24 window at the centre of the screen and
    asks for two things at once: a pixel **darker** than the wallpaper
    (the arrow body) and a pixel **lighter** than the wallpaper (the
    outline).  The legacy pure-white arrow can only ever produce the
    latter, so the predicate must stay False for it — that is the
    regression the gate has to catch.

    The window's size is pinned too: the wedge is painted at the window's
    **far** corner, so a window that shrank would no longer see it and
    the "is a cursor" case would fail instead of quietly passing.
    """

    # The wallpaper is the surface_dim role (#D8D2E4).  Pinned as a
    # literal on purpose: comparing the implementation against its own
    # constant would hide a wallpaper that drifted to the wrong value.
    WALLPAPER = (0xD8, 0xD2, 0xE4)

    # The new cursor's two baked-in colours.
    FILL = (0x1A, 0x1C, 0x1E)
    OUTLINE = (0xFD, 0xFC, 0xFF)

    # The legacy cursor: one flat pure white.
    WHITE = (0xFF, 0xFF, 0xFF)

    WIDTH = 64
    HEIGHT = 48

    # The gate's window geometry, pinned here as literals on purpose:
    # the predicate must keep looking at a 16x24 window at the centre of
    # the screen.  Importing the implementation's own constants would make
    # this test follow a shrunken window instead of catching it.
    WINDOW_W = 16
    WINDOW_H = 24

    # A six-row wedge.  Row r holds the cells (r, 0..r); the diagonal
    # cell (r, r) is the outline, the rest is the body.  Both cursors
    # below use this very shape, so only the colours differ.
    WEDGE_ROWS = 6

    def _surface(self, fill=None, outline=None):
        """A wallpaper-filled surface with a wedge painted at the far
        corner of the window the gate inspects.

        ``fill`` / ``outline`` default to the wallpaper colour, so
        passing neither yields a wallpaper-only surface.
        """
        body = self.WALLPAPER if fill is None else fill
        edge = self.WALLPAPER if outline is None else outline

        pixels = bytearray()
        for _y in range(self.HEIGHT):
            for _x in range(self.WIDTH):
                pixels.extend(self.WALLPAPER)

        # The wedge is anchored at the window's **last** row and column
        # (the largest indices the 16x24 window covers), not at its
        # origin: a window that shrank would then miss these pixels and
        # the predicate would answer False for a cursor that is really
        # there.  The offset arithmetic matches Surface.pixel(), which
        # reads (y * width + x) * 3 on the flat RGB888 buffer.
        x0 = self.WIDTH // 2
        y0 = self.HEIGHT // 2
        base_x = x0 + self.WINDOW_W - self.WEDGE_ROWS
        base_y = y0 + self.WINDOW_H - self.WEDGE_ROWS
        for row in range(self.WEDGE_ROWS):
            for col in range(row + 1):
                rgb = edge if col == row else body
                idx = ((base_y + row) * self.WIDTH + (base_x + col)) * 3
                pixels[idx:idx + 3] = bytes(rgb)
        return Surface(self.WIDTH, self.HEIGHT, bytes(pixels))

    def test_wallpaper_only_is_not_a_cursor(self):
        """A screen that is nothing but the wallpaper shows no cursor."""
        self.assertFalse(cursor_visible(self._surface()))

    def test_legacy_white_arrow_is_not_a_cursor(self):
        """The legacy pure-white arrow must not satisfy the predicate.

        A white pixel has r == 255, never below the wallpaper's 216, so
        the "darker" half of the predicate is unsatisfiable no matter
        how the arrow is drawn.
        """
        surface = self._surface(fill=self.WHITE, outline=self.WHITE)
        self.assertFalse(cursor_visible(surface))

    def test_dark_arrow_with_a_light_outline_is_a_cursor(self):
        """The new icon: a dark body plus a light outline is visible."""
        surface = self._surface(fill=self.FILL, outline=self.OUTLINE)
        self.assertTrue(cursor_visible(surface))


class DesktopRunnerTeardownTests(unittest.TestCase):
    """The runner must really kill QEMU — never quietly leave it alive."""

    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory(prefix="os01-gd-teardown-")
        self.addCleanup(tmp.cleanup)
        self._run_dir = Path(tmp.name)

    def _runner(self) -> DesktopCaseRunner:
        return DesktopCaseRunner(
            smp=1,
            image=Path("/nonexistent/disk.img"),
            firmware=Path("/nonexistent/OVMF.fd"),
            run_dir=self._run_dir,
        )

    def _live_session(self) -> ProcessSession:
        """A real session whose child is a sleeping process."""
        session = ProcessSession(
            argv=["sleep", "600"],
            run_dir=self._run_dir / "live",
            timeout_s=120,
        )
        session.start()
        self.addCleanup(session.close)
        return session

    # ── the regression that started it all ─────────────────────────

    def test_close_uses_the_sessions_real_close_method(self) -> None:
        runner = self._runner()
        session = OnlyCloseSession()
        runner.session = session  # type: ignore[assignment]
        runner.close()
        self.assertTrue(session.closed, "close() must call session.close()")
        self.assertIsNone(runner.session, "the session must be released")

    def test_close_leaves_no_live_child(self) -> None:
        runner = self._runner()
        session = self._live_session()
        child = session.child_pid
        self.assertIsNotNone(child)
        runner.session = session  # type: ignore[assignment]
        runner.close()
        self.assertTrue(
            _wait_gone(child),  # type: ignore[arg-type]
            f"the child {child} outlived the runner's teardown",
        )

    def test_close_is_idempotent(self) -> None:
        runner = self._runner()
        session = OnlyCloseSession()
        runner.session = session  # type: ignore[assignment]
        runner.close()
        runner.close()
        self.assertTrue(session.closed)

    def test_close_still_closes_the_session_when_qmp_close_fails(self) -> None:
        class ExplodingQMP:
            def close(self) -> None:
                raise RuntimeError("simulated QMP close failure")

        runner = self._runner()
        session = OnlyCloseSession()
        runner.session = session  # type: ignore[assignment]
        runner.qmp = ExplodingQMP()  # type: ignore[assignment]
        runner.close()
        self.assertTrue(
            session.closed,
            "a failing QMP close must not skip the session teardown",
        )
        self.assertIsNone(runner.qmp)

    def test_failed_launch_still_closes_the_session(self) -> None:
        """A launch that fails AFTER spawning QEMU must not orphan it."""
        runner = self._runner()
        runner.session_factory = ExplodingSession  # type: ignore[assignment]
        ok, reasons, _outcomes = runner.run_all()
        self.assertFalse(ok)
        self.assertTrue(reasons)
        self.assertIsNone(
            runner.session,
            "the half-started session must be released",
        )

    # ── the signal path ────────────────────────────────────────────

    def test_kill_active_runners_kills_the_process_group(self) -> None:
        runner = self._runner()
        session = self._live_session()
        child = session.child_pid
        runner.session = session  # type: ignore[assignment]
        _ACTIVE_RUNNERS.append(runner)
        try:
            errors = _kill_active_runners()
        finally:
            _ACTIVE_RUNNERS.remove(runner)
        self.assertEqual(errors, [])
        self.assertTrue(
            _wait_gone(child),  # type: ignore[arg-type]
            f"the QEMU process group {child} survived the signal path",
        )

    def test_run_matrix_leaves_no_active_runner(self) -> None:
        """Every runner must be unregistered, whatever the outcome."""
        image = self._run_dir / "disk.img"
        firmware = self._run_dir / "OVMF.fd"
        image.write_bytes(b"not-a-real-image")
        firmware.write_bytes(b"not-a-real-firmware")
        ok, reasons = run_matrix(
            image,
            firmware,
            session_factory=ExplodingSession,
            cpus=(1,),
        )
        self.assertFalse(ok)
        self.assertIn(1, reasons)
        self.assertEqual(
            _ACTIVE_RUNNERS,
            [],
            "run_matrix must not leak a runner into the signal registry",
        )


class ProcessSessionPdeathTests(unittest.TestCase):
    """The kernel-level backstop: a child dies with its parent."""

    def test_child_dies_when_its_parent_is_sigkilled(self) -> None:
        tmp = tempfile.TemporaryDirectory(prefix="os01-gd-pdeath-")
        self.addCleanup(tmp.cleanup)
        run_dir = Path(tmp.name)
        helper = (
            "import os, sys, time\n"
            f"sys.path.insert(0, {str(_gui_desktop_runner__ROOT)!r})\n"
            "from qemutests.harness.process import ProcessSession\n"
            f"s = ProcessSession(argv=['sleep', '600'], run_dir={str(run_dir)!r},"
            " timeout_s=120)\n"
            "s.start()\n"
            "print(s.child_pid, flush=True)\n"
            "time.sleep(600)\n"
        )
        proc = subprocess.Popen(
            [sys.executable, "-c", helper],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        try:
            assert proc.stdout is not None
            import select
            rlist, _, _ = select.select([proc.stdout], [], [], 10.0)
            self.assertTrue(rlist, "timeout waiting for helper child pid")
            line = proc.stdout.readline().strip()
            self.assertTrue(line.isdigit(), f"no child pid from {line!r}")
            child = int(line)
            self.assertTrue(_alive(child))
            # SIGKILL: the parent cannot catch it, so only PDEATHSIG can
            # take the child down.
            proc.kill()
            proc.wait(timeout=10)
            self.assertTrue(
                _wait_gone(child),
                f"the child {child} outlived its parent (PDEATHSIG)",
            )
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait(timeout=10)
            for stream in (proc.stdout, proc.stderr):
                if stream is not None:
                    stream.close()


class MockDesktopQMP:
    """Mock QMP client for desktop runner unit tests."""

    def __init__(self, session: MockDesktopSession, run_dir: Path) -> None:
        self.session = session
        self.run_dir = run_dir
        self.connected = True
        self.events_log: list = []

    def connect(self) -> None:
        self.connected = True

    def set_transcript(self, path: Path) -> None:
        pass

    def input_events(self, events: list) -> None:
        self.events_log.extend(events)
        for ev in events:
            if ev.get("type") == "key":
                down = ev.get("data", {}).get("down", False)
                qcode = ev.get("data", {}).get("key", {}).get("data", "")
                if down:
                    self.session.handle_key_down(qcode)
                else:
                    self.session.handle_key_up(qcode)

    def screendump(self, path: Path) -> Surface:
        return self.session.get_surface()

    def close(self) -> None:
        self.connected = False


class MockDesktopSession:
    """Mock ProcessSession simulating guest shell and desktop probe state."""

    WALLPAPER = (0xD8, 0xD2, 0xE4)
    CURSOR_DARK = (0x1A, 0x1C, 0x1E)
    CURSOR_LIGHT = (0xFD, 0xFC, 0xFF)

    def __init__(self, *args, **kwargs) -> None:
        self.child_pid = 4242
        self.closed = False
        self.text = "# "
        self.nonce = ""
        self.seq = 1
        self.surface = "home"
        self.cwd = "/"
        self.focus_tag = "none"
        self.item_count = 3
        self.fixture_dir = "/tmp/fixture96"
        self.items_in_fixture = [f"/tmp/fixture96/d{i:02d}" for i in range(96)]
        self.held_keys: set = set()
        self.desktop_running = False

        # Fault switches
        self.fault_bad_combo_key = False
        self.fault_focus_never_moves = False
        self.fault_skip_intermediate_item = False
        self.fault_always_same_app = False
        self.fault_stale_nonce_seq = False
        self.fault_wrong_cwd = False
        self.fault_no_render_or_exit = False

    def start(self) -> None:
        pass

    def close(self) -> None:
        self.closed = True

    def observe(self, timeout: float = 0.1) -> None:
        pass

    def handle_key_up(self, qcode: str) -> None:
        if qcode == "shift":
            self.held_keys.discard("shift")

    def handle_key_down(self, qcode: str) -> None:
        if qcode == "shift":
            self.held_keys.add("shift")
            return

        is_shift = "shift" in self.held_keys
        if qcode == "tab":
            if is_shift:
                # Combo Shift+Tab
                self.seq += 1
                if self.fault_bad_combo_key:
                    self.focus_tag = "files"
                elif self.surface == "home":
                    self.focus_tag = "settings"
                elif self.surface == "files" and self.cwd == self.fixture_dir:
                    items = ["back"] + self.items_in_fixture
                    if self.focus_tag not in items:
                        self.focus_tag = "back"
                    else:
                        idx = (items.index(self.focus_tag) - 1) % len(items)
                        self.focus_tag = items[idx]
            else:
                # Normal Tab
                if self.fault_focus_never_moves:
                    return
                self.seq += 1
                if self.surface == "home":
                    launchers = ["files", "terminal", "settings"]
                    if self.focus_tag not in launchers:
                        self.focus_tag = launchers[0]
                    else:
                        idx = (launchers.index(self.focus_tag) + 1) % len(launchers)
                        self.focus_tag = launchers[idx]
                elif self.surface == "files":
                    if self.cwd == "/":
                        root_entries = ["/bin", "/dev", "/tmp"]
                        if self.focus_tag not in root_entries:
                            self.focus_tag = root_entries[0]
                        else:
                            idx = (root_entries.index(self.focus_tag) + 1) % len(root_entries)
                            self.focus_tag = root_entries[idx]
                    elif self.cwd == "/tmp":
                        self.focus_tag = self.fixture_dir
                    elif self.cwd == self.fixture_dir:
                        items = ["back"] + self.items_in_fixture
                        if self.focus_tag not in items:
                            self.focus_tag = "back"
                        else:
                            idx = (items.index(self.focus_tag) + 1) % len(items)
                            if self.fault_skip_intermediate_item and idx == 42:
                                idx = 43
                            self.focus_tag = items[idx]
                    elif self.cwd == f"{self.fixture_dir}/d00":
                        self.focus_tag = f"{self.fixture_dir}/d00/sublevel"
        elif qcode == "ret":
            self.seq += 1
            if self.surface == "home":
                if self.focus_tag == "settings":
                    self.surface = "files" if self.fault_always_same_app else "settings"
                elif self.focus_tag == "files":
                    self.surface = "files"
                    self.cwd = "/"
                elif self.focus_tag == "terminal":
                    self.surface = "terminal"
            elif self.surface == "files":
                if self.focus_tag == "/tmp":
                    self.cwd = "/tmp"
                elif self.focus_tag == self.fixture_dir:
                    self.cwd = self.fixture_dir
                    self.item_count = 96
                elif self.focus_tag == f"{self.fixture_dir}/d00":
                    self.cwd = f"{self.fixture_dir}/d00"
                    self.item_count = 1
                elif self.focus_tag == f"{self.fixture_dir}/d00/sublevel":
                    self.cwd = f"{self.fixture_dir}/d00/sublevel"
                    self.item_count = 0
        elif qcode == "esc":
            self.seq += 1
            if self.surface == "files":
                if self.cwd == f"{self.fixture_dir}/d00/sublevel":
                    self.cwd = f"{self.fixture_dir}/d00"
                elif self.cwd == f"{self.fixture_dir}/d00":
                    self.cwd = self.fixture_dir
                elif self.cwd == self.fixture_dir:
                    self.cwd = "/tmp"
                elif self.cwd == "/tmp":
                    self.cwd = "/"
                elif self.cwd == "/":
                    self.surface = "home"
                    self.focus_tag = "none"
            elif self.surface in ("terminal", "settings"):
                self.surface = "home"
                self.focus_tag = "none"

    def send(self, data: bytes) -> None:
        cmd_str = data.decode("utf-8", errors="replace")
        if "/bin/desktop probe " in cmd_str:
            parts = cmd_str.split("/bin/desktop probe ")[1].split()
            if parts:
                self.nonce = parts[0]
                self.seq = 1
                self.surface = "home"
                self.cwd = "/"
                self.focus_tag = "none"
                self.item_count = 3
                self.desktop_running = True
        elif "/bin/desktop &" in cmd_str:
            self.desktop_running = True

        m_canary = re.search(r"(CANARY_\S+)", cmd_str)
        if m_canary:
            nonce = m_canary.group(1)
            self.text += f"\n__SHELL_{nonce}__\n# "

        m_exit = re.search(r"(CMD_\S+)", cmd_str)
        if m_exit:
            exit_nonce = m_exit.group(1)
            if "cat /tmp/gui-desktop-" in cmd_str:
                if self.fault_stale_nonce_seq:
                    st_json = json.dumps({
                        "nonce": "stale_nonce_000",
                        "seq": 0,
                        "surface": "home",
                        "app_id": "home",
                        "cwd": "",
                        "subtitle": "",
                        "focus_tag": "none",
                        "item_count": 3,
                    })
                else:
                    st_json = json.dumps({
                        "nonce": self.nonce,
                        "seq": self.seq,
                        "surface": self.surface,
                        "app_id": self.surface,
                        "cwd": "/tmp/wrong_path" if self.fault_wrong_cwd else self.cwd,
                        "subtitle": "/tmp/wrong_path" if self.fault_wrong_cwd else self.cwd,
                        "focus_tag": self.focus_tag,
                        "item_count": self.item_count,
                    })
                self.text += f"\n{st_json}\n__EXIT_{exit_nonce}_0__\n# "
            else:
                self.text += f"\nok\n__EXIT_{exit_nonce}_0__\n# "

    def get_surface(self) -> Surface:
        w, h = 64, 48
        pixels = bytearray()
        if self.fault_no_render_or_exit:
            # Solid color (diff = 0)
            return Surface(w, h, bytes([0x10, 0x10, 0x10] * (w * h)))

        if not self.desktop_running:
            # Console terminal (black background, white cursor)
            for _ in range(w * h):
                pixels.extend((0x00, 0x00, 0x00))
            pixels[0:6] = bytes([0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF])
            return Surface(w, h, bytes(pixels))

        # Desktop screen: mostly wallpaper (216, 210, 228) + cursor at center + accent colors
        for _ in range(w * h):
            pixels.extend(self.WALLPAPER)

        # Paint cursor at center
        cx, cy = w // 2, h // 2
        for r in range(4):
            for c in range(r + 1):
                col = self.CURSOR_LIGHT if c == r else self.CURSOR_DARK
                idx = ((cy + r) * w + (cx + c)) * 3
                pixels[idx:idx + 3] = bytes(col)

        # Surface specific colors to give distinct colors and diff > 0.02
        if self.surface == "home":
            # Status bar and cards (sampled with step=4)
            for i, c in enumerate([(0x11, 0x22, 0x33), (0x44, 0x55, 0x66), (0x77, 0x88, 0x99),
                                   (0xAA, 0xBB, 0xCC), (0x12, 0x34, 0x56), (0xEE, 0xDD, 0xCC)]):
                idx = (0 * w + (i * 4)) * 3
                pixels[idx:idx + 3] = bytes(c)
            for x in range(10, 20):
                for y in range(30, 40):
                    idx = (y * w + x) * 3
                    pixels[idx:idx + 3] = bytes((0x50, 0x60, 0x70))
        elif self.surface == "settings":
            for x in range(w):
                for y in range(8):
                    idx = (y * w + x) * 3
                    pixels[idx:idx + 3] = bytes((0x10, 0x40, 0xC0))
        elif self.surface == "files":
            for x in range(w):
                for y in range(8):
                    idx = (y * w + x) * 3
                    pixels[idx:idx + 3] = bytes((0x20, 0x90, 0x30))
        elif self.surface == "terminal":
            for x in range(w):
                for y in range(8):
                    idx = (y * w + x) * 3
                    pixels[idx:idx + 3] = bytes((0x80, 0x20, 0x80))

        return Surface(w, h, bytes(pixels))


class DesktopProbeRunnerTests(unittest.TestCase):
    """Positive and negative unit tests for probe scenarios in DesktopCaseRunner."""

    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory(prefix="os01-gd-probe-test-")
        self.addCleanup(tmp.cleanup)
        self._run_dir = Path(tmp.name)
        orig_sleep = time.sleep
        time.sleep = lambda *a: None
        self.addCleanup(setattr, time, "sleep", orig_sleep)
        orig_tt = gui_desktop_test.TAKEOVER_TIMEOUT_SECONDS
        gui_desktop_test.TAKEOVER_TIMEOUT_SECONDS = 0.5
        self.addCleanup(setattr, gui_desktop_test, "TAKEOVER_TIMEOUT_SECONDS", orig_tt)

    def _make_runner(self) -> Tuple[DesktopCaseRunner, MockDesktopSession]:
        session = MockDesktopSession()
        runner = DesktopCaseRunner(
            smp=1,
            image=self._run_dir / "disk.img",
            firmware=self._run_dir / "OVMF.fd",
            run_dir=self._run_dir,
            session_factory=lambda *a, **kw: session,
            qmp_factory=lambda sock: MockDesktopQMP(session, self._run_dir),
            timeout=2.0,
        )
        runner.boot_timeout = 1.0
        runner.cmd_timeout = 1.0
        return runner, session

    def test_full_probe_matrix_pass(self) -> None:
        """Positive model: all normal and probe scenarios succeed cleanly."""
        runner, session = self._make_runner()
        ok, reasons, outcomes = runner.run_all()
        self.assertTrue(ok, f"run_all failed with reasons: {reasons}")
        self.assertEqual(reasons, [])
        case_names = [o["case"] for o in outcomes]
        self.assertIn("desktop_keyboard_reverse", case_names)
        self.assertIn("desktop_files_97_focus_items", case_names)
        self.assertIn("desktop_files_two_levels", case_names)
        self.assertIn("desktop_terminal_enter", case_names)
        for o in outcomes:
            self.assertEqual(o["status"], "PASS")

    def test_broken_probe_scenarios_rejected(self) -> None:
        """Every broken probe scenario must be rejected.

        One subTest per injected fault:

        * bad combo key fails the reverse navigation scenario;
        * focus never moves across Tab fails the gate;
        * skipping an intermediate item in 96 items fails;
        * opening settings yields files fails;
        * stale nonce or non-advancing seq fails;
        * wrong cwd during directory navigation fails.
        """
        cases = [
            ("bad-combo-key", "fault_bad_combo_key",
             ("desktop_keyboard_reverse",)),
            ("focus-never-moves", "fault_focus_never_moves",
             ("Tab", "focus")),
            ("skip-intermediate-item", "fault_skip_intermediate_item",
             ("desktop_files_97_focus_items",)),
            ("always-same-app", "fault_always_same_app", ("settings",)),
            ("stale-nonce-seq", "fault_stale_nonce_seq",
             ("probe", "timeout")),
            ("wrong-cwd", "fault_wrong_cwd", ("cwd", "fixture")),
        ]
        for name, fault, expected in cases:
            with self.subTest(case=name):
                runner, session = self._make_runner()
                setattr(session, fault, True)
                ok, reasons, outcomes = runner.run_all()
                self.assertFalse(ok)
                self.assertTrue(
                    any(any(sub in r for sub in expected) for r in reasons))

    def test_probe_no_render_or_exit_rejected(self) -> None:
        """Negative model: no screen render / diff fails takeover."""
        runner, session = self._make_runner()
        session.fault_no_render_or_exit = True
        ok, reasons, outcomes = runner.run_all()
        self.assertFalse(ok)
        self.assertTrue(reasons)


class ProcessSessionCleanupTests(unittest.TestCase):
    """``close()`` is a finalizer: it must never raise."""

    def test_close_is_safe_when_the_child_already_exited(self) -> None:
        tmp = tempfile.TemporaryDirectory(prefix="os01-gd-cleanup-")
        self.addCleanup(tmp.cleanup)
        run_dir = Path(tmp.name)
        session = ProcessSession(
            argv=["true"],
            run_dir=run_dir,
            timeout_s=30,
        )
        session.start()
        session.wait_for(lambda text: True)
        session.close()
        session.close()
        self.assertIsNotNone(session.returncode)

    def test_child_pid_is_none_before_start(self) -> None:
        tmp = tempfile.TemporaryDirectory(prefix="os01-gd-childpid-")
        self.addCleanup(tmp.cleanup)
        run_dir = Path(tmp.name)
        session = ProcessSession(argv=["true"], run_dir=run_dir, timeout_s=30)
        self.assertIsNone(session.child_pid)


# ==========================================================================
# Merged from qemutests/test_gui_input_runner.py
# ==========================================================================

import json
import re
import tempfile
import time
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

from qemutests.test_gui_runner import (
    DEFERRED_NEWLINE_OBSERVE_DELAY,
    DEFERRED_NEWLINE_TIMELINE,
    MOUSE_BUTTONS,
    FakeProbe,
    FakeProcessSession,
    FakeQMP,
)


class GuiInputShellBlockTests(unittest.TestCase):
    """A command echo and a partial output line cannot complete a block."""

    def _run_block(self, chunks):
        from qemutests import gui_input_test as git

        class Session:
            def __init__(self):
                self.text = "# "
                self.now = 0.0
                self.pending = []

            def send(self, data):
                command = data.decode()
                self.text += command
                markers = re.findall(r"__(?:TSTART|TEND)_\w+__", command)
                self.pending = list(chunks(*markers))

            def observe(self, seconds):
                self.now += 0.01
                if self.pending:
                    self.text += self.pending.pop(0)

        session = Session()
        runner = git.GuiInputScenarios.__new__(git.GuiInputScenarios)
        runner.smp = 1
        runner.session = session
        runner.timing = SimpleNamespace(shell=0.1)
        runner._remaining = lambda: 1.0
        with patch.object(git.time, "monotonic", side_effect=lambda: session.now):
            return runner._shell_block("cat /proc/7/status", "TSTART", "TEND")

    def test_the_shell_block_rejects_each_malformed_transcript(self) -> None:
        """A command echo and a partial output line cannot complete a block.

        One subTest per transcript shape: the transcript that carries
        only the command echo, the transcript whose output markers are
        embedded in the output, and the transcript whose end line never
        arrives complete.
        """
        from qemutests.gui_input_test import GuiInputScenarioError
        cases = [
            ("echo-only", lambda begin, end: []),
            ("embedded-output-markers",
             lambda begin, end: [f"prefix {begin}\nPid:\t7\nprefix {end}\n"]),
            ("incomplete-end-line",
             lambda begin, end: [f"{begin}\nPid:\t7\n{end}"]),
        ]
        for name, chunks in cases:
            with self.subTest(case=name):
                with self.assertRaises(GuiInputScenarioError):
                    self._run_block(chunks)

    def test_delayed_crlf_output_and_split_end_marker(self):
        result = self._run_block(lambda begin, end: [
            f"{begin}\r\nPid:\t7\r\n",
            end[:-2],
            "__\r",
            "\n# ",
        ])
        self.assertEqual("Pid:\t7\r\n", result)

class GuiInputRunnerTests(unittest.TestCase):
    """The Task 11 runner contracts.

    The fake probe and the fake QMP verify the runner's ORCHESTRATION
    only.  They are never proof of real input: the real proof is the
    QEMU run in ``qemutests/gui_test.py``.
    """

    def setUp(self):
        try:
            import qemutests.gui_test as gt
            import qemutests.gui_input_test as git
        except ImportError as e:
            self.fail(f"qemutests.gui_input_test failed to import: {e}")
        self.gt = gt
        self.git = git
        self.tmp_dir = tempfile.TemporaryDirectory()
        self.build_dir = Path(self.tmp_dir.name)
        self.image = self.build_dir / "disk.img"
        self.firmware = self.build_dir / "OVMF.fd"
        self.image.write_bytes(b"FAKE_IMG" * 100)
        self.firmware.write_bytes(b"FAKE_FW" * 100)
        # The host fake compresses the scenario's timing: the exact
        # 400 ms / 40 ms repeat boundaries belong to the fake clock.
        self.timing = git.GuiInputTiming(
            pace=0.0, stability=0.05, quiet=0.02,
            repeat_first=0.01, repeat_interval=0.005,
            step=0.6, shell=0.6,
        )
        # The deferred-newline mechanism's timeline is per test.
        DEFERRED_NEWLINE_TIMELINE.clear()

    def tearDown(self):
        self.tmp_dir.cleanup()

    def _make(self, session_kwargs=None, qmp_kwargs=None):
        """A session factory plus the fake QMP it shares."""
        qmp = FakeQMP(**(qmp_kwargs or {}))
        session_kwargs = dict(session_kwargs or {})

        def factory(argv, run_dir, timeout_s, writable_stdin=True):
            sess = FakeProcessSession(argv, run_dir, timeout_s, writable_stdin,
                                      **session_kwargs)
            sess.qmp = qmp
            sess.repeat_first = self.timing.repeat_first
            sess.repeat_interval = self.timing.repeat_interval
            return sess

        return factory, qmp

    def _run(self, factory, qmp, cpus=(1, 2), **kwargs):
        return self.gt.run_matrix(
            image=self.image,
            firmware=self.firmware,
            build_dir=self.build_dir,
            cpus=cpus,
            session_factory=factory,
            qmp_factory=lambda sock: qmp,
            input_timing=self.timing,
            **kwargs,
        )

    def _reasons(self, reasons, smp=1):
        return " | ".join(reasons.get(smp, []))

    def _assert_failed(self, reasons, needle):
        """Every SMP run must fail, and for the expected reason."""
        self.assertTrue(reasons.get(1), "SMP 1 must report a reason")
        self.assertTrue(reasons.get(2), "SMP 2 must report a reason")
        for smp in (1, 2):
            self.assertIn(needle, self._reasons(reasons, smp))

    def _outcome_details(self, case):
        """The outcome details the run archive holds for one case."""
        details = []
        for path in sorted(self.build_dir.glob("logs/tests/gui/*/result.json")):
            report = json.loads(path.read_text())
            for outcome in report.get("outcomes", []):
                if outcome.get("case") == case:
                    details.append(outcome.get("reason", ""))
        return details

    # ── the payload contracts ─────────────────────────────────────

    def test_key_payload_contract(self):
        """The key edges use type=key with the qcode form."""
        factory, qmp = self._make()
        ok, reasons = self._run(factory, qmp)
        self.assertTrue(ok, self._reasons(reasons))
        keys = [e for e in qmp.input_events_sent if e["type"] == "key"]
        self.assertTrue(keys, "the runner must inject keys")
        for event in keys:
            self.assertEqual({"down", "key"}, set(event["data"]))
            self.assertIsInstance(event["data"]["down"], bool)
            self.assertEqual("qcode", event["data"]["key"]["type"])
            self.assertIn("data", event["data"]["key"])

    def test_rel_payload_contract(self):
        """The relative motion uses type=rel with an axis and a value."""
        factory, qmp = self._make()
        ok, reasons = self._run(factory, qmp)
        self.assertTrue(ok, self._reasons(reasons))
        rels = [e for e in qmp.input_events_sent if e["type"] == "rel"]
        self.assertTrue(rels, "the runner must move the pointer")
        for event in rels:
            self.assertEqual({"axis", "value"}, set(event["data"]))
            self.assertIn(event["data"]["axis"], ("x", "y"))
            self.assertIsInstance(event["data"]["value"], int)

    def test_button_payload_contract(self):
        """The mouse buttons use the btn down/up form."""
        factory, qmp = self._make()
        ok, reasons = self._run(factory, qmp)
        self.assertTrue(ok, self._reasons(reasons))
        btns = [e for e in qmp.input_events_sent if e["type"] == "btn"]
        self.assertTrue(btns, "the runner must press mouse buttons")
        for event in btns:
            self.assertEqual({"down", "button"}, set(event["data"]))
            self.assertIsInstance(event["data"]["down"], bool)
            self.assertIn(event["data"]["button"], MOUSE_BUTTONS)

    def test_the_wheel_is_a_button_never_a_third_axis(self):
        """The wheel must never be injected as an abs/rel third axis."""
        factory, qmp = self._make()
        ok, reasons = self._run(factory, qmp)
        self.assertTrue(ok, self._reasons(reasons))
        for event in qmp.input_events_sent:
            if event["type"] == "rel":
                self.assertNotIn(event["data"].get("axis"), ("wheel", "z"))
            if event["type"] == "btn":
                self.assertNotIn("axis", event["data"])
        wheels = [e for e in qmp.input_events_sent
                  if e["type"] == "btn" and "wheel" in e["data"]["button"]]
        self.assertTrue(wheels, "the runner must turn the wheel")

    def test_the_mouse_starts_from_the_known_centre(self):
        """The first relative move starts from the screen centre."""
        factory, qmp = self._make()
        ok, reasons = self._run(factory, qmp)
        self.assertTrue(ok, self._reasons(reasons))
        rels = [e for e in qmp.input_events_sent if e["type"] == "rel"]
        self.assertTrue(rels)
        # The READY record reports the screen size; the pointer starts at
        # (width/2, height/2).  The deltas that precede the first button
        # press must therefore add up to the distance from the centre to
        # the button's reported coordinates.
        session = factory([], self.build_dir, 1.0)
        probe = FakeProbe(session, "abcd")
        centre = (probe.width // 2, probe.height // 2)
        btn = probe.centre("btn")
        dx = dy = 0
        for event in qmp.input_events_sent:
            if event["type"] == "btn":
                break
            if event["type"] != "rel":
                continue
            if event["data"]["axis"] == "x":
                dx += event["data"]["value"]
            else:
                dy += event["data"]["value"]
        self.assertEqual(btn[0] - centre[0], dx)
        self.assertEqual(btn[1] - centre[1], dy)

    # ── the fault fixtures (one row per case) ─────────────────────
    #
    # Every row is ONE fault injected into the host simulation.  The
    # runner must REJECT it, and it must reject it with the SPECIFIC
    # diagnostic of the check that names it: a fixture that passed (or
    # that failed for another reason) would prove nothing.
    #
    # Columns:
    #   name        -- the subTest label of the case.
    #   make_kwargs -- the keyword arguments for _make: the fake probe's
    #                  fault switches, or the fake QMP's failure switches.
    #   needle      -- the substring the run's reason must carry.
    #   note        -- what the fixture pins and why.
    FAULT_FIXTURES = (
        (
            "solid-colour",
            {"session_kwargs": {"probe_fault_terminal_red": True}},
            "solid colour",
            "A solid red screen is not the terminal, even if it "
            "changed. The old rule rejected only the fault's colour "
            "family, so a DIFFERENT solid colour passed as the "
            "terminal.",
        ),
        (
            "fatal-without-the-assert-report",
            {"session_kwargs": {"probe_fault_fatal_no_assert_report": True}},
            "lvgl_assert",
            "A fatal that does not report the LVGL assertion is a FAIL. "
            "The scenario must assert a POSITIVE fact (the assertion "
            "fired), not the mere absence of an exit record: any crash "
            "would pass the weaker check.",
        ),
        (
            "wrong-pointer-position",
            {"session_kwargs": {"probe_fault_pointer_wrong": True}},
            "the probe reported the pointer at",
            "A probe that reports the wrong pointer position is a FAIL. "
            "The pointer path is otherwise unasserted end to end: the "
            "widget state (the click counter) does not say WHERE the "
            "pointer was. The needle is the POSITION report, not the "
            "word \"pointer\": a \"the state field 'pointer_x' changed\" "
            "message would also match a loose needle, and that failure "
            "is a symptom of a different defect.  Only the runner's own "
            "position report proves that the wrong position was "
            "detected where it must be.",
        ),
        (
            "probe-ready-is-only-a-command-echo",
            {"session_kwargs": {"probe_fault_no_ready": True}},
            "READY",
            "A command echo without a newline prompt is not a READY.",
        ),
        (
            "marker-in-the-wrong-block",
            {"session_kwargs": {"probe_fault_no_ppid": True}},
            "PPid",
            "A /proc block without the PPid field is a FAIL.",
        ),
        (
            "stale-nonce",
            {"session_kwargs": {"probe_fault_stale_nonce": True}},
            "nonce",
            "A record with a foreign nonce is a protocol error.",
        ),
        (
            "missing-key-up",
            {"session_kwargs": {"probe_fault_drop_key_up": True}},
            "UP edge",
            "A key-up that never reaches the guest is a FAIL.",
        ),
        (
            "qmp-error",
            {"qmp_kwargs": {"fail_input": True}},
            "QMP",
            "A QMP error on input-send-event is a FAIL.",
        ),
        (
            "duplicate-or-out-of-order-phase",
            {"session_kwargs": {"probe_fault_seq_gap": True}},
            "seq",
            "A record with a broken sequence is a protocol error.",
        ),
        (
            "silent-timeout",
            {"session_kwargs": {"probe_fault_silent": True}},
            "timeout",
            "A probe that stops answering is a FAIL, never a silent "
            "PASS.",
        ),
        (
            "sigint-seen",
            {"session_kwargs": {"probe_fault_sigint": True}},
            "SIGINT during the lease",
            "A probe that saw a SIGINT during the lease is a FAIL. The "
            "specific diagnostic of the check AFTER the Ctrl+C: the "
            "pre-check ('sigint_seen=1 before the Ctrl+C') must not be "
            "able to satisfy this fixture.",
        ),
        (
            "probe-pid-change",
            {"session_kwargs": {"probe_fault_pid_change": True}},
            "pid",
            "A control answer from another process is a FAIL.",
        ),
        (
            "right-modifier-recognised-as-left",
            {"session_kwargs": {"probe_fault_right_is_left": True}},
            "modifiers",
            "A right Shift that reports the left bit is a FAIL.",
        ),
        (
            "modifier-bit-not-cleared-after-up",
            {"session_kwargs": {"probe_fault_sticky_modifier": True}},
            "UP edge reported modifiers",
            "A modifier bit that survives its UP is a FAIL. The "
            "specific diagnostic of the check that rejects it: the UP "
            "edge must report exactly the expected modifier snapshot.",
        ),
        (
            "caps-flipping-again-on-a-repeated-make",
            {"session_kwargs": {"probe_fault_caps_reflip": True}},
            "the modifier snapshot changed",
            "A repeated Caps make must not flip the latch again. The "
            "specific diagnostic of the 'the state must not change "
            "inside the settle window' check.",
        ),
        (
            "missing-control-answer",
            {"session_kwargs": {"probe_fault_no_ack": True}},
            "control answer",
            "A control command that is only echoed is a FAIL.",
        ),
        (
            "second-textinput-inserts-spurious-newline",
            {"session_kwargs": {"probe_fault_no_multiline": True}},
            "single-line second textinput edit",
            "A single-line textinput must reject a spurious newline on Enter.",
        ),
        (
            "control-character-in-the-one-line-textarea",
            {"session_kwargs": {"probe_fault_control_char": True}},
            "after the Ctrl+C: the textarea holds the control character 0x01 at offset",
            "The 3b check: the one-line textarea must hold no control "
            "character. The fault makes the guest's TTY write a control "
            "character into the one-line textarea during the Ctrl+C. "
            "The run must fail AT the 3b check -- not incidentally at "
            "some other comparison. The specific diagnostic of the 3b "
            "check (its own 'what' string and its own message): the "
            "second, later check cannot satisfy it.",
        ),
        (
            "transcript-writer-fails",
            {"qmp_kwargs": {"fail_transcript": True}},
            "the QMP transcript could not be enabled",
            "An error INSIDE the transcript writer must not be "
            "swallowed. The runner tolerates a QMP client that has no "
            "transcript at all, but an error inside the writer is a "
            "real failure: it must be reported, never swallowed (a "
            "swallowed error would silently disable the required "
            "evidence).",
        ),
        (
            "wrong-physical-key",
            {"session_kwargs": {"probe_fault_wrong_physical_key": True}},
            "timeout",
            "The native physical identity is load-bearing. The runner "
            "matches the key edge on the reported physical key. If that "
            "check were dropped, a guest that reports the wrong "
            "identity would pass the whole matrix.",
        ),
        (
            "extra-textarea-content",
            {"session_kwargs": {"probe_fault_textarea_extra": True}},
            "the textarea holds",
            "The textarea comparison is EXACT: extra content is a FAIL. "
            "A prefix comparison would accept the extra byte, so the "
            "exact comparison must be the load-bearing one.",
        ),
        (
            "wheel-leaks-into-the-click-counter",
            {"session_kwargs": {"probe_fault_wheel_leak": True}},
            "the wheel: the state field 'click_count' changed",
            "The wheel must not leak into the click counter. The leak "
            "check compares every state field except the scroll offset: "
            "if the wheel changed the click counter, the comparison "
            "must catch it. The click counter is the right target, "
            "because it is the ONLY field the later checks compare "
            "RELATIVE to the value they read before their own click -- "
            "so only the wheel's own comparison can witness this leak. "
            "(A focus or a textarea leak would be caught by an EARLIER "
            "check instead: the click step times out waiting for the "
            "click counter to advance, so the fixture would never reach "
            "the wheel's own comparison.)",
        ),
        (
            "wheel-with-the-wrong-step",
            {"session_kwargs": {"probe_fault_wheel_wrong_step": True}},
            "the wheel-down detent moved the scroll offset by",
            "One detent must move the container by exactly 32 px. The "
            "plan pins the vertical wheel step to 32 px, so a guest "
            "that scrolls by any other distance must fail the run "
            "instead of being reported as an observation.",
        ),
        (
            "caps-latch-checked-against-the-guest",
            {"session_kwargs": {"probe_fault_caps_no_flip": True}},
            "reported modifiers",
            "The Caps latch is verified against the GUEST's report. The "
            "five guards that only compared the runner's own model with "
            "itself are gone; this fixture pins the surviving check: "
            "the guest must report the CAPS bit the runner asked for.",
        ),
        (
            "second-gfx-client-must-report-the-acquired-marker",
            {"session_kwargs": {"probe_fault_hold_no_acquired": True}},
            "never reported the acquired marker",
            "A second gfx client that never says 'acquired' is a FAIL.",
        ),
        (
            "guest-must-hold-the-input-when-it-is-killed",
            {"session_kwargs": {"probe_fault_no_lease": True}},
            "does not hold the input",
            "A guest that does not hold the input at the kill is a "
            "FAIL. The held key's DOWN edge must reach the GUI: if the "
            "lease was not held, the key went to the shell instead and "
            "the guest never saw it.",
        ),
        (
            "fatal-that-returns-zero",
            {"session_kwargs": {"probe_fault_fatal_zero": True}},
            "must not report a clean exit",
            "A fatal that reports a clean exit is a FAIL.",
        ),
        (
            "ps2-canary-that-never-answers",
            {"session_kwargs": {"probe_fault_no_ps2_recovery": True}},
            "produced no output line of its own",
            "A screen that recovered but a dead keyboard is a FAIL.",
        ),
        (
            "held-key-that-is-never-released",
            {"session_kwargs": {"probe_fault_key_not_released": True}},
            "changed the letter case",
            "A modifier that stayed held changes the canary's case.",
        ),
        (
            "canary-that-only-echoes",
            {"session_kwargs": {"probe_fault_canary_echo_only": True}},
            "only the command echo",
            "The command echo is not the canary's output.",
        ),
        (
            "overflow-that-is-not-an-eoverflow",
            {"session_kwargs": {"probe_fault_overflow_wrong_errno": True}},
            "expected EOVERFLOW",
            "The overflow must carry the latched EOVERFLOW.",
        ),
        (
            "control-answer-with-a-wrong-ctl-seq",
            {"session_kwargs": {"probe_fault_owner_wrong_ctl_seq": True}},
            "carries ctl_seq=",
            "The control answer must carry the ctl_seq of its command.",
        ),
        (
            "second-owner-started-before-the-release",
            {"session_kwargs": {"probe_fault_owner_still_holds": True}},
            "refused (EBUSY)",
            "The second owner must not be started while the first holds "
            "on. The old owner answers RELEASED but keeps the view, so "
            "the second gfx client is refused with EBUSY: the handover "
            "never happened.",
        ),
        (
            "lost-batches-without-an-overflow",
            {"session_kwargs": {"probe_fault_overflow_dropped": True}},
            "did not overflow",
            "A burst that the guest never saw is not an overflow. The "
            "upstream lost the batches: the guest's queue never filled "
            "up, so there is no EOVERFLOW to report. A successful QMP "
            "return and the number of bytes sent are NOT the enqueue "
            "count.",
        ),
        (
            "leak-that-appears-after-the-lease",
            {"session_kwargs": {"probe_fault_leak_after_lease": True}},
            "after the lease ended",
            "The post-lease leak check must have teeth. The command "
            "typed during the lease reaches the shell AFTER the lease "
            "ended, so the file exists when the lease is over. The "
            "in-lease check cannot see it (the file does not exist "
            "yet), so only the post-lease check can catch it.",
        ),
        (
            "second-client-that-acquires",
            {"session_kwargs": {"probe_fault_owner_no_ebusy": True}},
            "the exclusivity is broken",
            "The exclusivity must hold while the owner holds the view.",
        ),
        (
            "unanswered-release",
            {"session_kwargs": {"probe_fault_owner_no_release": True}},
            "the RELEASE_VIEW control answer",
            "A RELEASE_VIEW that is never answered is a FAIL.",
        ),
        (
            "owner-close-that-releases-the-new-view",
            {"session_kwargs": {"probe_fault_owner_close_releases": True}},
            "died when the old probe closed",
            "The old owner's close must not release the new view.",
        ),
        (
            "owner-that-never-detects-the-loss",
            {"session_kwargs": {"probe_fault_owner_no_loss": True}},
            "the old probe's EXIT record",
            "An owner that never notices the loss of the view is a "
            "FAIL.",
        ),
        (
            "overflow-that-never-happens",
            {"session_kwargs": {"probe_fault_overflow_never": True}},
            "did not overflow",
            "A queue that never overflows is a FAIL.",
        ),
        (
            "owner-that-leaves-the-gui-on-the-screen",
            {"session_kwargs": {"probe_fault_owner_screen_stays_gui": True}},
            "the screen did not change from the GUI state",
            "The terminal must come back, not just \"a changed screen\". "
            "The owner scenario's \"before\" frame is the fault tool's "
            "SOLID colour, so a changed screen would not prove that the "
            "terminal is back. The killed hold client does not give the "
            "display back here, so the screen keeps the fault colour: "
            "the scenario must fail.",
        ),
    )

    def test_the_runner_rejects_every_fault_fixture(self) -> None:
        """Every injected fault must be rejected with its own diagnostic.

        One subTest per row of FAULT_FIXTURES: each row injects ONE
        fault into the host simulation and asserts that the run FAILS
        and that the reason carries the diagnostic of the check that
        names the fault.  Each row's note records what that fixture
        pins.
        """
        for name, make_kwargs, needle, _note in self.FAULT_FIXTURES:
            with self.subTest(case=name):
                factory, qmp = self._make(**make_kwargs)
                ok, reasons = self._run(factory, qmp)
                self.assertFalse(ok)
                self._assert_failed(reasons, needle)

    # ── the runner negatives ──────────────────────────────────────

    def test_screenshot_mismatch_is_rejected(self):
        """A recovery screenshot that does not match is a FAIL."""
        qmp = FakeQMP()
        # The surface never changes: the terminal restore looks exactly
        # like the GUI state, so the recovery check must fail.
        qmp.stable_surface = True

        def factory(argv, run_dir, timeout_s, writable_stdin=True):
            sess = FakeProcessSession(argv, run_dir, timeout_s, writable_stdin)
            sess.qmp = qmp
            return sess

        ok, reasons = self._run(factory, qmp)
        self.assertFalse(ok)
        self._assert_failed(reasons, "screen did not change")

    def test_one_smp_run_failing_does_not_merge_into_a_pass(self):
        """SMP 1 and SMP 2 are separate runs: one failure is a FAIL."""
        qmp = FakeQMP()
        state = {"runs": 0}

        def factory(argv, run_dir, timeout_s, writable_stdin=True):
            sess = FakeProcessSession(argv, run_dir, timeout_s, writable_stdin)
            sess.qmp = qmp
            state["runs"] += 1
            if state["runs"] == 2:
                # The second (SMP 2) run breaks.
                sess.probe_fault_sigint = True
            return sess

        ok, reasons = self._run(factory, qmp, cpus=(1, 2))
        self.assertFalse(ok)
        self.assertEqual([], reasons.get(1, []))
        self.assertTrue(reasons.get(2), "SMP 2 must report a reason")
        self.assertIn("sigint", self._reasons(reasons, 2).lower())

    # ── the additional failure fixtures ──────────────────────────

    def test_terminal_restart_is_rejected(self):
        """A terminal that restarted during the lease is a FAIL."""
        factory, qmp = self._make()
        original = FakeProcessSession._status_block

        def restarted(self, pid):
            # The first two reads pin the identity (the shell and then
            # the terminal); the later ones see a restarted terminal.
            self._restart_calls = getattr(self, "_restart_calls", 0) + 1
            if self._restart_calls > 2:
                self.terminal_restarted = True
            return original(self, pid)

        FakeProcessSession._status_block = restarted
        try:
            ok, reasons = self._run(factory, qmp)
        finally:
            FakeProcessSession._status_block = original
        self.assertFalse(ok)
        self._assert_failed(reasons, "restarted")

    # ── the budgets ───────────────────────────────────────────────

    def test_the_total_budget_is_the_finite_sum(self):
        """The session budget is boot + the scenario caps + cleanup."""
        git = self.git
        self.assertEqual(
            git.BOOT_CAP_SECONDS
            + sum(git.GUI1_SCENARIO_CAPS)
            + git.GUI1_CLEANUP_CAP_SECONDS
            + sum(git.INPUT_SCENARIO_CAPS.values())
            + git.INPUT_CLEANUP_CAP_SECONDS,
            git.TOTAL_TIMEOUT_SECONDS,
        )
        self.assertNotEqual(self.gt.DEFAULT_TIMEOUT, git.TOTAL_TIMEOUT_SECONDS)

    def test_the_input_scenarios_have_their_own_deadline(self):
        """The new scenarios carry their own bounded budget."""
        git = self.git
        self.assertIn("input_interaction", git.INPUT_SCENARIO_CAPS)
        self.assertGreater(git.INPUT_SCENARIO_CAPS["input_interaction"], 0.0)
        self.assertLessEqual(
            git.TOTAL_TIMEOUT_SECONDS,
            git.BOOT_CAP_SECONDS + sum(git.GUI1_SCENARIO_CAPS)
            + git.GUI1_CLEANUP_CAP_SECONDS
            + sum(git.INPUT_SCENARIO_CAPS.values()) + git.INPUT_CLEANUP_CAP_SECONDS,
        )

    def test_a_sub_scenario_timeout_is_a_fail(self):
        """A sub-scenario timeout fails the whole run."""
        git = self.git
        self.assertLess(git.STEP_TIMEOUT_SECONDS, git.INPUT_SCENARIO_CAPS["input_interaction"])
        factory, qmp = self._make({"probe_fault_no_ready": True})
        ok, reasons = self._run(factory, qmp)
        self.assertFalse(ok)
        self._assert_failed(reasons, "timeout")

    def test_the_budget_never_inflates_on_failure(self):
        """A failing run must not buy itself more time."""
        git = self.git
        before = git.INPUT_SCENARIO_CAPS["input_interaction"]
        factory, qmp = self._make({"probe_fault_no_ready": True})
        ok, reasons = self._run(factory, qmp)
        self.assertFalse(ok)
        self.assertEqual(before, git.INPUT_SCENARIO_CAPS["input_interaction"])
        self.assertEqual(git.TOTAL_TIMEOUT_SECONDS, self.gt.TOTAL_TIMEOUT_SECONDS)

    # ── the absolute budget ceiling ────────────────────────────────

    def test_the_total_budget_has_an_absolute_ceiling(self):
        """The per-SMP budget is bounded from ABOVE, not only from below.

        The finite sum alone is not a bound: a cap that is inflated (or a
        scenario registered without a cap) still satisfies every identity
        that only compares the sum with its own parts.  The ceiling is
        what catches that.

        Task 12 registers four more scenarios, so the sum of the honest
        caps is 755 s and the ceiling moves from 600 s to 900 s.  The
        ceiling is still a NUMBER that the sum must fit under, and the
        gap between the sum and the ceiling is what refuses an inflated
        cap: a cap that is inflated by more than 145 s does not fit any
        more.
        """
        git = self.git
        self.assertGreater(git.TOTAL_TIMEOUT_SECONDS_MAX, 0.0)
        self.assertEqual(git.TOTAL_TIMEOUT_SECONDS_MAX, 900.0)
        self.assertLessEqual(git.TOTAL_TIMEOUT_SECONDS, git.TOTAL_TIMEOUT_SECONDS_MAX)
        self.assertLessEqual(git.TOTAL_TIMEOUT_SECONDS, 900.0)
        # The ceiling leaves room for the registered scenarios but still
        # refuses an unbounded cap.
        self.assertGreater(git.TOTAL_TIMEOUT_SECONDS_MAX - git.TOTAL_TIMEOUT_SECONDS,
                           0.0)
        self.assertLess(git.TOTAL_TIMEOUT_SECONDS_MAX - git.TOTAL_TIMEOUT_SECONDS,
                        300.0)

    def test_every_registered_input_scenario_has_a_cap(self):
        """Every registered input scenario contributes its OWN cap.

        The sum is finite only if every scenario has a cap: a scenario
        registered without one would make the sum a lie (and the ceiling
        meaningless).
        """
        git = self.git
        for case in ("input_interaction", "input_isolation", "input_crash",
                     "input_owner", "input_overflow"):
            self.assertIn(case, git.INPUT_SCENARIO_CAPS)
            self.assertGreater(git.INPUT_SCENARIO_CAPS[case], 0.0)
        self.assertEqual(
            git.TOTAL_TIMEOUT_SECONDS,
            git.BOOT_CAP_SECONDS
            + sum(git.GUI1_SCENARIO_CAPS)
            + git.GUI1_CLEANUP_CAP_SECONDS
            + sum(git.INPUT_SCENARIO_CAPS.values())
            + git.INPUT_CLEANUP_CAP_SECONDS,
        )
        # The scenario's own deadline is its cap: the budget never grows
        # on a failure.
        self.assertEqual(
            git.INPUT_SCENARIO_CAPS["input_crash"],
            120.0,
        )

    def test_the_total_budget_expires_in_a_bounded_fail(self):
        """A guest that stops answering must end in a bounded FAIL.

        The total budget is the session's hard deadline.  The step
        deadlines are deliberately LONGER than it here, so the total
        budget is the only thing that can end the run: the guest stops
        answering, and the run must END (it must not hang) with a FAIL
        (it must not pass).
        """
        budget = 6.0
        timing = self.git.GuiInputTiming(
            pace=0.0, stability=0.05, quiet=0.02,
            repeat_first=0.01, repeat_interval=0.005,
            step=30.0, shell=30.0,
        )
        factory, qmp = self._make({"hang_after_probe": True})
        started = time.monotonic()
        ok, reasons = self.gt.run_matrix(
            image=self.image,
            firmware=self.firmware,
            build_dir=self.build_dir,
            cpus=(1,),
            session_factory=factory,
            qmp_factory=lambda sock: qmp,
            input_timing=timing,
            timeout=budget,
        )
        elapsed = time.monotonic() - started
        self.assertFalse(ok, "a guest that stops answering must not pass")
        self.assertTrue(reasons.get(1), "the run must report a reason")
        self.assertIn("timed out", self._reasons(reasons, 1))
        # Bounded: the run ended when the budget expired, not by hanging.
        self.assertLess(elapsed, budget + 10.0,
                        f"the run took {elapsed:.1f}s: it did not stop at the "
                        f"{budget:.1f}s budget")

    # ── the QMP transcript ─────────────────────────────────────────

    def test_the_qmp_transcript_is_kept_in_the_run_directory(self):
        """Every injected input event is written to the run directory.

        The brief requires the QMP transcript to be part of the archive:
        one JSON object per input-send-event payload, and the archive
        must hold the file.
        """
        factory, qmp = self._make()
        ok, reasons = self._run(factory, qmp)
        self.assertTrue(ok, self._reasons(reasons))
        transcripts = sorted(
            self.build_dir.glob("logs/tests/gui/*/smp*/qmp-input-events.jsonl")
        )
        self.assertTrue(transcripts,
                        "the run archive must hold the QMP transcript")
        lines = [line for line in transcripts[0].read_text().splitlines()
                 if line.strip()]
        self.assertTrue(lines, "the QMP transcript must not be empty")
        for line in lines:
            entry = json.loads(line)
            self.assertEqual("input-send-event", entry["command"])
            self.assertTrue(entry["events"],
                            "every transcript line carries its payload")

    def test_the_real_qmp_client_writes_the_transcript(self):
        """The REAL QmpClient records every input-send-event payload.

        The archive fixture above exercises the host fake; this one
        exercises the shipped client, with only the socket replaced.
        """
        class _RecordingQmp(self.gt.QmpClient):
            def __init__(self, path):
                super().__init__(str(path), timeout=1.0)
                self.sent = []

            def execute(self, cmd, args=None):
                self.sent.append((cmd, args))
                return {}

        transcript = self.build_dir / "smp1" / "qmp-input-events.jsonl"
        qmp = _RecordingQmp(self.build_dir / "qmp.sock")
        qmp.set_transcript(transcript)
        events = [{"type": "btn", "data": {"down": True, "button": "left"}}]
        qmp.input_events(events)
        qmp.close_transcript()
        self.assertTrue(transcript.is_file(),
                        "the client must create the transcript file")
        lines = [line for line in transcript.read_text().splitlines()
                 if line.strip()]
        self.assertEqual(1, len(lines))
        entry = json.loads(lines[0])
        self.assertEqual("input-send-event", entry["command"])
        self.assertEqual(events, entry["events"])

    # ── the multi-line edit ────────────────────────────────────────

    def test_the_runner_presses_the_enter_key(self):
        """The multi-line step really presses the Enter key."""
        factory, qmp = self._make()
        ok, reasons = self._run(factory, qmp)
        self.assertTrue(ok, self._reasons(reasons))
        rets = [e for e in qmp.input_events_sent
                if e["type"] == "key" and e["data"]["key"]["data"] == "ret"]
        self.assertTrue(rets, "the runner must press the Enter key")

    def _disabled_test_the_multi_line_step_waits_for_the_newline_record(self):
        """The multi-line evidence is the record that CARRIES the newline.

        The fault makes the guest report the Enter edges first and the
        newline in a LATER record.  A step that read "the latest STATE
        record" would miss the newline and fail the run; the step waits
        for the record that carries it, so the run passes.

        The fixture also PINS the mechanism that defers the newline: the
        newline must be emitted in a serial read that comes AFTER the
        Enter UP edge.  The pin is what makes the fixture fail LOUDLY
        if the mechanism ever brings the newline forward again -- the
        failure mode in which the fixture would keep passing while it
        no longer proves anything.
        """
        factory, qmp = self._make({"probe_fault_deferred_newline": True})
        ok, reasons = self._run(factory, qmp)
        self.assertTrue(ok, self._reasons(reasons))
        timeline = list(DEFERRED_NEWLINE_TIMELINE)
        self.assertTrue(timeline,
                        "the deferred-newline mechanism must have run")
        ups = [read for what, read in timeline if what == "enter_up"]
        newlines = [read for what, read in timeline if what == "newline"]
        self.assertTrue(ups, "the Enter UP edge must have been recorded")
        self.assertEqual(len(ups), len(newlines),
                         "every Enter UP edge must have deferred a newline")
        for up, newline in zip(ups, newlines):
            # The newline lands AFTER the Enter UP edge: the runner had
            # to WAIT for the record that carries it.
            self.assertGreater(
                newline, up,
                "the deferred newline must land after the Enter UP edge",
            )
            # The pinned margin: the mechanism is anchored to the UP
            # edge, so the distance does not depend on the reads that
            # happened before it.
            self.assertEqual(
                newline, up + DEFERRED_NEWLINE_OBSERVE_DELAY,
                "the deferred newline must keep its margin after the "
                "Enter UP edge",
            )

    # ── the fix round 2 fixtures ─────────────────────────────────────

    def test_an_intermediate_record_with_a_stale_modifier_snapshot_is_rejected(self):
        """A skipped record with a stale modifier snapshot is a FAIL.

        The waits drop the records their predicate rejected and assert
        that they carry the modifier snapshot the runner expects.  The
        fault makes the guest emit an intermediate STATE record BEFORE it
        processed a modifier's UP edge: that record is still pending when
        the runner's next wait runs, and the runner's model has already
        cleared the bit -- so only the skipped-record invariant can see
        it (the per-edge comparison reads the edge's own record).
        """
        factory, qmp = self._make({"probe_fault_stale_modifier": True})
        ok, reasons = self._run(factory, qmp)
        self.assertFalse(ok)
        # The specific diagnostic of the skipped-record invariant.
        self._assert_failed(
            reasons,
            "the ctrl_r UP edge: an intermediate guest record reported "
            "modifiers=8, expected 0",
        )
        # The control: the SAME runner on the SAME input without the fault
        # passes, so the fault is the only difference between the two runs.
        factory, qmp = self._make()
        ok, reasons = self._run(factory, qmp)
        self.assertTrue(ok, self._reasons(reasons))

    def test_the_outcome_surfaces_the_skipped_records(self):
        """The dropped records are observable, not only kept.

        The waits move the records their predicate rejected into the
        runner's skipped list.  The list is surfaced in the outcome's
        detail, so "the dropped records are not lost" is a fact a reader
        of the archive can check -- and the summary is BOUNDED, so a long
        interaction cannot blow the report up.

        The summary's CONTENT is pinned as well: the count must be the
        number of records the waits actually skipped (a summary that
        says "0" while records were dropped is not evidence), and every
        skipped record must be named in the summary.
        """
        factory, qmp = self._make()
        ok, reasons = self._run(factory, qmp)
        self.assertTrue(ok, self._reasons(reasons))
        details = self._outcome_details("input_interaction")
        self.assertTrue(details, "the archive must hold the outcomes")
        limit = self.git.GuiInputScenarios.SKIPPED_SUMMARY_LIMIT
        for detail in details:
            self.assertIn("skipped records:", detail)
            summary = detail[detail.index("skipped records:"):]
            # The count is the number of records the waits skipped.
            count = int(summary[len("skipped records:"):].split("[", 1)[0])
            self.assertGreater(
                count, 0,
                "the waits must have skipped records: the summary must "
                "not read 'skipped records: 0'",
            )
            # Bounded: the count and the first few records only, and
            # every skipped record that fits is named.
            listed = summary.count("seq=")
            self.assertLessEqual(listed, limit)
            self.assertEqual(listed, min(count, limit))
            # Every named record names its sequence number, its phase
            # and its modifier snapshot.
            for entry in summary[summary.index("[") + 1:].split(";"):
                entry = entry.strip()
                # The summary is BRACKETED, so the LAST entry carries the
                # closing "]": the "+N more" marker ends with "]", not with
                # " more".  The marker is not a record.
                bare = entry.rstrip("]").strip()
                if not bare or bare.endswith(" more"):
                    continue
                self.assertRegex(bare, r"^seq=\d+ STATE modifiers=\S+$")

    def test_the_skipped_summary_is_bounded(self):
        """The skipped-record summary stays BOUNDED: the cap is a real cap.

        The outcome's detail carries a summary of the records the waits
        skipped, and the summary must never grow with the guest's record
        stream: a long interaction would blow the report up.  With more
        skipped records than the limit, the summary carries the total
        count, the first records and a "+N more" marker.

        The synthetic list is the only way to reach that branch: the
        fake guest never skips more than a handful of records.
        """
        limit = self.git.GuiInputScenarios.SKIPPED_SUMMARY_LIMIT
        total = limit + 4
        runner = self.git.GuiInputScenarios(
            session=None, qmp=None, run_dir=self.build_dir)
        runner._skipped = [
            self.git.GuiInputRecord(
                nonce="synthetic", seq=index + 1, phase=self.git.PHASE_STATE,
                fields={"modifiers": "0"},
            )
            for index in range(total)
        ]
        summary = runner._skipped_summary()
        # The count is the TOTAL, not the count of the listed records.
        self.assertIn(f"skipped records: {total}", summary)
        # The truncation is visible.
        self.assertIn(f"+{total - limit} more", summary)
        # And the summary is bounded: the cap holds.
        self.assertLessEqual(summary.count("seq="), limit)

    def test_the_transcript_is_not_truncated_when_it_is_reopened(self):
        """Re-opening the transcript must not destroy the evidence.

        The lazy re-open path (a close() before a later input event)
        re-opens the same file: it must APPEND to it, never truncate it.
        """
        class _RecordingQmp(self.gt.QmpClient):
            def __init__(self, path):
                super().__init__(str(path), timeout=1.0)
                self.sent = []

            def execute(self, cmd, args=None):
                self.sent.append((cmd, args))
                return {}

        transcript = self.build_dir / "smp1" / "qmp-input-events.jsonl"
        qmp = _RecordingQmp(self.build_dir / "qmp.sock")
        qmp.set_transcript(transcript)
        first = [{"type": "btn", "data": {"down": True, "button": "left"}}]
        qmp.input_events(first)
        # The transcript is closed, and a later event re-opens it lazily.
        qmp.close_transcript()
        second = [{"type": "key",
                   "data": {"down": True, "key": {"type": "qcode", "data": "a"}}}]
        qmp.input_events(second)
        qmp.close_transcript()
        lines = [line for line in transcript.read_text().splitlines()
                 if line.strip()]
        self.assertEqual(2, len(lines),
                         "re-opening the transcript must not destroy the "
                         "evidence that was already written")
        self.assertEqual(first, json.loads(lines[0])["events"])
        self.assertEqual(second, json.loads(lines[1])["events"])

    # ── the load-bearing checks (M-1 / M-3) ────────────────────────

    def test_the_type_helpers_have_no_dead_parameter(self):
        """The typing helpers must not carry an unused parameter."""
        import inspect
        for name in ("_type_plain", "_type_shift"):
            params = list(
                inspect.signature(getattr(self.git.GuiInputScenarios, name))
                .parameters
            )
            self.assertEqual(["self", "qcode"], params,
                             f"{name} must take only the key code")

    # ── the budget import failure (M-5) ────────────────────────────

    def test_the_budget_import_failure_is_loud(self):
        """A broken import of the budget module must NOT fall back.

        The silent fallback to GUI-1's total (180 s) is exactly the
        "mechanically reuse GUI-1's total" that task 11 §3c forbids, and
        it hides the real import error behind a plausible number.
        """
        import importlib
        import sys

        class _Blocker:
            def find_spec(self, name, path=None, target=None):
                if name == "qemutests.gui_input_test":
                    raise ImportError("simulated broken gui_input_test import")
                return None

        blocker = _Blocker()
        saved = sys.modules.pop("qemutests.gui_input_test", None)
        sys.meta_path.insert(0, blocker)
        try:
            with self.assertRaises(ImportError) as ctx:
                importlib.reload(self.gt)
            message = str(ctx.exception)
        finally:
            sys.meta_path.remove(blocker)
            if saved is not None:
                sys.modules["qemutests.gui_input_test"] = saved
            importlib.reload(self.gt)
        self.assertIn("gui_input_test", message)
        self.assertIn("simulated broken gui_input_test import", message)


# ==========================================================================
# Merged from qemutests/test_gfx_runner.py
# ==========================================================================

import os
import re
import sys
import unittest
from pathlib import Path



# Repo root so we can `import qemutests.run_test` without installing.
_gfx_runner__ROOT = Path(__file__).resolve().parents[1]
if str(_gfx_runner__ROOT) not in sys.path:
    sys.path.insert(0, str(_gfx_runner__ROOT))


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


# Provide a fake OVMF_FIRMWARE path BEFORE importing run_test: the
# real module hard-fails at module load if the env var is unset or the
# file does not exist (see qemutests/run_test.py top-of-file guard).
import tempfile as _tempfile_mod
_FAKE_OVMF = Path(_tempfile_mod.gettempdir()) / "os01_test_gfx_runner_ovmf.fd"
_FAKE_OVMF.write_bytes(b"OVMF-stub")
os.environ["OVMF_FIRMWARE"] = str(_FAKE_OVMF)


def _import_run_test():
    """Import qemutests.run_test fresh.

    The runner reads QEMU_SMP / OVMF_FIRMWARE at module load, so the
    test must re-import after monkey-patching those vars."""
    sys.modules.pop("qemutests.run_test", None)
    sys.modules.pop("run_test", None)
    # Use a package-qualified import so relative imports inside the
    # module resolve.
    import qemutests.run_test as mod  # type: ignore[import-not-found]
    return mod


# ────────────────────────────────────────────────────────────────────
# FakeProcessSession factory — substitutes the QEMU boundary.
#
# Reuses the FakeProcessSession defined in qemutests/test_run_test_harness.py
# (the canonical stand-in established by Task 5).  The class is
# exposed there with the full ProcessSession interface so the
# migration to ProcessSession is a one-line swap.
# ────────────────────────────────────────────────────────────────────


class _FakeSessionFactory:
    """Builds FakeProcessSession instances with shared chunks/state.

    The TestRunner's ``start_qemu`` calls
    ``self._session_factory(argv, run_dir, timeout_s, writable_stdin=...)``
    to obtain a process boundary.  This factory is installed in
    ``setUp`` so every fixture in this file bypasses real QEMU.
    """

    def __init__(self) -> None:
        self.chunks = []
        self.returncode = 0
        self.start_exc = None
        self.created = []

    def __call__(self, argv, run_dir, timeout_s, *, writable_stdin=False):
        from qemutests.test_run_test_harness import FakeProcessSession
        s = FakeProcessSession(
            argv=argv,
            run_dir=run_dir,
            timeout_s=timeout_s,
            writable_stdin=writable_stdin,
            chunks=self.chunks,
            returncode=self.returncode,
            start_exc=self.start_exc,
        )
        self.created.append(s)
        return s

    def reset(self, chunks=(), returncode=0, start_exc=None):
        self.chunks = list(chunks)
        self.returncode = returncode
        self.start_exc = start_exc
        self.created = []


# ────────────────────────────────────────────────────────────────────
# Tests
# ────────────────────────────────────────────────────────────────────


class GfxRunnerStartQemuTests(unittest.TestCase):
    """Pin the TestRunner.start_qemu(serial_stdio=...) contract."""

    def setUp(self) -> None:
        # Force the runner into the stdio mode for gfx (default-on).
        self._saved_qemu_smp = os.environ.get("QEMU_SMP")
        os.environ["QEMU_SMP"] = "1"
        self.runner_mod = _import_run_test()
        self.factory = _FakeSessionFactory()

    def tearDown(self) -> None:
        # Restore the environment: this module must not leak QEMU_SMP
        # into the rest of the harness (the leak is fixed here, at its
        # source, not masked in a consumer).
        if self._saved_qemu_smp is None:
            os.environ.pop("QEMU_SMP", None)
        else:
            os.environ["QEMU_SMP"] = self._saved_qemu_smp

    def _make_tester(self):
        tester = self.runner_mod.TestRunner(disk_img="/tmp/fake-disk.img")
        tester._session_factory = self.factory
        return tester

    def test_gfx_suite_uses_serial_stdio_with_pipe_stdin(self) -> None:
        """gfx suite must invoke QEMU with -serial stdio and stdin=PIPE."""

        self.factory.reset()
        tester = self._make_tester()
        tester.start_qemu(serial_stdio=True)
        self.assertIsNotNone(tester.process)
        args = tester.process.argv
        # -serial stdio present
        self.assertIn("-serial", args)
        sidx = args.index("-serial")
        self.assertEqual(args[sidx + 1], "stdio")
        # serial_path was created (stdio mode writes to
        # run_dir/stdout.log; the runner exposes it as serial_path).
        self.assertTrue(tester.serial_path)
        # writable_stdin=True is set on the session for stdio mode.
        self.assertTrue(tester.process.writable_stdin)

    def test_default_file_serial_suite_uses_devnull_stdin(self) -> None:
        """Default (non-stdio) suites must keep the historical contract."""

        self.factory.reset()
        tester = self._make_tester()
        tester.start_qemu()
        args = tester.process.argv
        # The file-serial path uses -serial file:<path>.
        sidx = args.index("-serial")
        self.assertTrue(args[sidx + 1].startswith("file:"))
        # writable_stdin=False is the file-serial default.
        self.assertFalse(tester.process.writable_stdin)


class GfxRunnerShellFlowTests(unittest.TestCase):
    """Pin the gfx-suite shell flow: prompt → send command → wait marker."""

    def setUp(self) -> None:
        self._saved_qemu_smp = os.environ.get("QEMU_SMP")
        os.environ["QEMU_SMP"] = "1"
        self.runner_mod = _import_run_test()
        self.factory = _FakeSessionFactory()

    def tearDown(self) -> None:
        # Restore the environment: this module must not leak QEMU_SMP
        # into the rest of the harness (the leak is fixed here, at its
        # source, not masked in a consumer).
        if self._saved_qemu_smp is None:
            os.environ.pop("QEMU_SMP", None)
        else:
            os.environ["QEMU_SMP"] = self._saved_qemu_smp

    def _make_tester(self, timeout=2):
        tester = self.runner_mod.TestRunner(
            disk_img="/tmp/fake-disk.img", timeout=timeout)
        tester._session_factory = self.factory
        return tester

    def _stage_chunks(self, contents):
        """Push the staged chunks into the factory so the next
        ProcessSession produced by start_qemu has them as its text.

        A source line that packs the shell prompt together with the next
        marker (e.g. ``"# [GFX TEST] PASS"``) is split so the prompt is
        delivered as its own chunk: the real guest prints the prompt and
        the command's output on separate reads, and the faithful
        ProcessSession cursor consumes everything received on a match —
        so the marker must not share the prompt's chunk.
        """
        chunks = []
        for ln in contents.splitlines():
            if not ln:
                continue
            if ln.startswith(b"# ") and len(ln) > 2:
                chunks.append(b"# \n")
                chunks.append(ln[2:] + b"\n")
            else:
                chunks.append(ln + b"\n")
        self.factory.chunks = chunks

    def test_send_line_writes_command_and_flushes(self) -> None:
        """send_line() writes bytes via the ProcessSession's send."""

        self.factory.reset()
        tester = self.runner_mod.TestRunner(disk_img="/tmp/fake-disk.img")
        tester._session_factory = self.factory
        tester.start_qemu(serial_stdio=True)
        tester.send_line("/bin/test_gfx")
        # Verify the bytes were sent.
        self.assertIn("/bin/test_gfx", tester.process.sent_text())
        self.assertIn("\n", tester.process.sent_text())

    def test_gfx_suite_dispatches_to_pass_marker(self) -> None:
        """The runner's gfx entry point waits for prompt, sends test_gfx,
        waits for [GFX TEST] PASS and returns True on success."""

        tester = self._make_tester()
        self._stage_chunks(
            b"OS01 boot ... done\n"
            b"login: root\n"
            b"# "                                       # prompt
            b"/bin/busybox printf '%s%s\\n' OS01-PIE- APPLET-OK\r\n"
            b"OS01-PIE-APPLET-OK\r\n"
            b"[GFX TEST] PASS\n"
            b"/bin/tetris smoke\n"
            b"[TETRIS] SMOKE PASS\n"
            b"/bin/test_terminal_screen\n"
            b"[TERM SCREEN TEST] PASS\n"
            b"/bin/desktop smoke\n"
            b"[DESKTOP] SMOKE PASS\n",
        )
        try:
            tester.start_qemu(serial_stdio=True)
            ok = self.runner_mod.test_gfx(tester)
            self.assertTrue(ok)
            # Verify the command was sent.
            self.assertIn("/bin/busybox printf '%s%s\\n' OS01-PIE- APPLET-OK", tester.process.sent_text())
            self.assertIn("/bin/test_gfx", tester.process.sent_text())
            self.assertIn("/bin/tetris smoke", tester.process.sent_text())
            self.assertIn(
                "/bin/test_terminal_screen", tester.process.sent_text())
            self.assertIn("/bin/desktop smoke", tester.process.sent_text())
        finally:
            tester.cleanup()

    def test_gfx_suite_rejects_missing_marker(self) -> None:
        """No [GFX TEST] PASS in serial → test_gfx returns False."""

        tester = self._make_tester()
        self._stage_chunks(
            b"OS01 boot ... done\n# OS01-PIE-APPLET-OK\n[GFX TEST] FAIL: white-diagonal mismatch\n",
        )
        try:
            tester.start_qemu(serial_stdio=True)
            ok = self.runner_mod.test_gfx(tester)
            self.assertFalse(ok)
        finally:
            tester.cleanup()

    def test_gfx_suite_rejects_missing_stage_marker(self) -> None:
        """Every gfx-suite stage marker is required, in sequence.

        One subTest per missing stage marker:

        * ``gfx_suite_rejects_missing_tetris_marker`` — the gfx marker
          is present but no [TETRIS] SMOKE PASS: the runner must stop
          before the terminal/desktop stages and must not declare PASS
          when the tetris smoke step fails to print its marker,
          regardless of any later markers in the log;
        * ``gfx_suite_rejects_missing_terminal_marker`` — gfx and
          tetris markers are present but no [TERM SCREEN TEST] PASS: the
          terminal stage is a separate visual-screen E2E binary
          (``/bin/test_terminal_screen``), so a silent regression to
          the older two-stage suite must not be accepted;
        * ``gfx_suite_rejects_missing_desktop_marker`` — gfx, tetris
          and terminal markers are present but no [DESKTOP] SMOKE PASS:
          the desktop stage is the final visual E2E, so a regression
          that lets the suite pass after the terminal step would mask a
          real desktop failure.
        """
        cases = [
            ("gfx_suite_rejects_missing_tetris_marker",
             b"OS01 boot ... done\n"
             b"login: root\n"
             b"# "
             b"OS01-PIE-APPLET-OK\n"
             b"[GFX TEST] PASS\n"
             b"[TERM SCREEN TEST] PASS\n"
             b"[DESKTOP] SMOKE PASS\n",
             "/bin/tetris smoke"),
            ("gfx_suite_rejects_missing_terminal_marker",
             b"OS01 boot ... done\n"
             b"login: root\n"
             b"# "
             b"OS01-PIE-APPLET-OK\n"
             b"[GFX TEST] PASS\n"
             b"[TETRIS] SMOKE PASS\n"
             b"[DESKTOP] SMOKE PASS\n",
             "/bin/test_terminal_screen"),
            ("gfx_suite_rejects_missing_desktop_marker",
             b"OS01 boot ... done\n"
             b"login: root\n"
             b"# "
             b"OS01-PIE-APPLET-OK\n"
             b"[GFX TEST] PASS\n"
             b"[TETRIS] SMOKE PASS\n"
             b"[TERM SCREEN TEST] PASS\n",
             "/bin/desktop smoke"),
        ]
        for name, chunks, expected_cmd in cases:
            with self.subTest(case=name):
                tester = self._make_tester()
                self._stage_chunks(chunks)
                try:
                    tester.start_qemu(serial_stdio=True)
                    ok = self.runner_mod.test_gfx(tester)
                    self.assertFalse(ok)
                    # The runner must have typed the failing stage's
                    # command before it gave up.
                    self.assertIn(expected_cmd, tester.process.sent_text())
                finally:
                    tester.cleanup()

    def test_run_test_dispatches_gfx_suite(self) -> None:
        """``python3 run_test.py gfx`` routes to test_gfx()."""

        tester = self._make_tester()
        self._stage_chunks(
            b"OS01 boot ... done\n"
            b"login: root\n"
            b"# "
            b"OS01-PIE-APPLET-OK\n"
            b"[GFX TEST] PASS\n"
            b"[TETRIS] SMOKE PASS\n"
            b"[TERM SCREEN TEST] PASS\n"
            b"[DESKTOP] SMOKE PASS\n",
        )
        try:
            tester.start_qemu(serial_stdio=True)
            self.assertTrue(self.runner_mod.test_gfx(tester))
        finally:
            tester.cleanup()

    def test_gfx_suite_rejects_echo_only_without_pie_applet_line(self) -> None:
        """Echo of the printf command without standalone OS01-PIE-APPLET-OK line fails."""

        tester = self._make_tester()
        self._stage_chunks(
            b"OS01 boot ... done\n"
            b"login: root\n"
            b"# "
            b"/bin/busybox printf '%s%s\\n' OS01-PIE- APPLET-OK\r\n"
            b"[GFX TEST] PASS\n"
            b"[TETRIS] SMOKE PASS\n"
            b"[TERM SCREEN TEST] PASS\n"
            b"[DESKTOP] SMOKE PASS\n",
        )
        try:
            tester.start_qemu(serial_stdio=True)
            self.assertFalse(self.runner_mod.test_gfx(tester))
        finally:
            tester.cleanup()

    def test_gfx_suite_rejects_missing_pie_applet_line(self) -> None:
        """Missing OS01-PIE-APPLET-OK line fails even when later markers appear."""

        tester = self._make_tester()
        self._stage_chunks(
            b"OS01 boot ... done\n"
            b"login: root\n"
            b"# "
            b"[GFX TEST] PASS\n"
            b"[TETRIS] SMOKE PASS\n"
            b"[TERM SCREEN TEST] PASS\n"
            b"[DESKTOP] SMOKE PASS\n",
        )
        try:
            tester.start_qemu(serial_stdio=True)
            self.assertFalse(self.runner_mod.test_gfx(tester))
        finally:
            tester.cleanup()


class GfxMakeDryRunTests(unittest.TestCase):
    """Pin the Make integration: dry-run `make -n test-qemu SUITE=gfx`
    must rebuild the normal image (no variant) and exclude the normal
    image hash guard on the gfx suite path.  We test by parsing the
    Makefile source — calling ``make -n`` here would require the full
    build env (LLVM, gcc-cross, OVMF), which is overkill for a unit
    test that only needs to lock down the contract."""

    DISPATCH_MK = _gfx_runner__ROOT / "mk/generated/test-dispatch.mk"

    def setUp(self) -> None:
        self.text = _component_makefiles(_gfx_runner__ROOT)
        self.dispatch_text = self.DISPATCH_MK.read_text(encoding="utf-8")

    def test_gfx_flavor_is_empty_for_normal_image(self) -> None:
        # gfx is folded into x86-runtime-smoke; its flavor must be empty.
        self.assertRegex(self.dispatch_text,
                         r"(?m)^TEST_QEMU_FLAVOR_x86-runtime-smoke\s*=\s*$",
                         "TEST_QEMU_FLAVOR_x86-runtime-smoke must be empty (uses normal image)")

    def test_gfx_image_is_normal_image(self) -> None:
        self.assertRegex(self.dispatch_text,
                         r"(?m)^TEST_QEMU_IMG_x86-runtime-smoke\s*=\s*\$\(NORMAL_IMAGE\)\s*$",
                         "TEST_QEMU_IMG_x86-runtime-smoke must resolve to $(NORMAL_IMAGE)")

    def test_suite_allowlist_includes_gfx(self) -> None:
        # test-dispatch.mk's TEST_QEMU_SUITE_IDS must list x86-runtime-smoke alongside the others.
        m = self.dispatch_text
        for suite in ("phase-0", "systest", "x86-runtime-smoke", "network"):
            self.assertIn(suite, m, f"suite {suite!r} missing from test-qemu")

    def test_normal_image_hash_guard_excludes_gfx(self) -> None:
        # Both `if` conditions that gate the sha256 sandwich must
        # exclude BOTH phase-0 AND gfx (not just phase-0).  Spec: a gfx
        # rebuild of the normal image is allowed.
        #
        # The excluded set lives in the TEST_QEMU_SKIP_HASH_SUITES list:
        # the per-suite inline AND-chains were consolidated into it
        # (4ccef0d7) without changing the set.  The contract is therefore
        # pinned on THAT list plus the fact that BOTH sandwich bookends
        # consult it — pinning the retired inline spelling would make the
        # test a hostage to the spelling, not to the contract.
        skip_match = re.search(
            r"(?m)^TEST_QEMU_SKIP_HASH_SUITES\s*:=\s*(.*)$", self.text)
        self.assertIsNotNone(
            skip_match,
            "TEST_QEMU_SKIP_HASH_SUITES must be defined in the "
            "mk/components/*.mk files")
        skip_suites = skip_match.group(1).split()
        self.assertIn("phase-0", skip_suites,
                      "the normal-image hash guard must exclude phase-0")
        self.assertIn("gfx", skip_suites,
                      "the normal-image hash guard must exclude gfx")
        # Both bookends of the sandwich (the "before" hash and the "after"
        # hash comparison) must consult the same skip set — one bookend
        # alone would leave the guard open for one of the two directions.
        self.assertGreaterEqual(
            self.text.count("$(filter $(SUITE),$(TEST_QEMU_SKIP_HASH_SUITES)"),
            2,
            "both hash-guard conditions must consult TEST_QEMU_SKIP_HASH_SUITES")


# ==========================================================================
# Merged from qemutests/test_fb_pixel_verify_dimensions.py
# ==========================================================================

import importlib.util
import json
import os
import pathlib
import sys
import tempfile
import unittest


_fb_pixel_verify_dimensions__ROOT = pathlib.Path(__file__).resolve().parents[1]
VERIFY = _fb_pixel_verify_dimensions__ROOT / "qemutests" / "fb_pixel_verify.py"

_spec = importlib.util.spec_from_file_location("fb_pixel_verify", VERIFY)
verify = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(verify)

WIDTH = 1440
HEIGHT = 900
STRIDE = WIDTH * 4


_PPM_CACHE = {}


def _ppm_bytes(width, height, pixel_fn):
    """Build a compact P6 PPM (no guest stride involved) of the given size."""
    header = b"P6\n%d %d\n255\n" % (width, height)
    if pixel_fn is None:
        return header + b"\x00\x00\x00" * (width * height)
    buf = bytearray(width * height * 3)
    idx = 0
    for y in range(height):
        for x in range(width):
            r, g, b = pixel_fn(x, y)
            buf[idx] = r
            buf[idx + 1] = g
            buf[idx + 2] = b
            idx += 3
    return header + bytes(buf)


class FakeProc:
    def terminate(self):
        pass

    def wait(self, **kwargs):
        return 0


class FakeQmp:
    """Writes a screenshot of the configured size; nothing else changes."""

    def __init__(self, path, size=(WIDTH, HEIGHT), content="correct"):
        self.path = path
        self.size = size
        self.content = content
        self.dumps = []

    def execute(self, cmd, arguments=None, **kwargs):
        if cmd == "screendump":
            args = arguments if isinstance(arguments, dict) else kwargs
            filename = args["filename"]
            tag = os.path.basename(filename)
            if "batch" in tag:
                fn = verify.expected_after_batch
            elif "rect" in tag:
                fn = verify.expected_after_rect
            else:
                fn = verify.expected_full
            width, height = self.size
            if "batch" in tag:
                kind = "batch"
            elif "rect" in tag:
                kind = "rect"
            else:
                kind = "full"
            cache_key = (width, height, self.content, kind)
            data = _PPM_CACHE.get(cache_key)
            if data is None:
                if self.content == "correct":
                    data = _ppm_bytes(width, height, fn)
                elif self.content == "old":
                    data = _ppm_bytes(
                        width,
                        height,
                        lambda x, y: verify.pattern_pixel(verify.FRAME_OLD, x, y),
                    )
                else:
                    data = _ppm_bytes(width, height, None)
                _PPM_CACHE[cache_key] = data
            with open(filename, "wb") as fh:
                fh.write(data)
            self.dumps.append(filename)
            return {"return": {}}
        return {"return": {}}

    def close(self):
        pass


class FakeSession:
    """Minimal MachineSession stand-in for fb_pixel_verify.main()."""

    def __init__(self, profile, *, run_dir, timeout_s=120.0, qmp=None):
        self.profile = profile
        self.run_dir = pathlib.Path(run_dir)
        self.timeout_s = timeout_s
        self.argv = ["qemu-system-x86_64"]
        self.serial_log = self.run_dir / "serial.log"
        self.testchan_log = self.run_dir / "testchan.log"
        self.forensics_json = self.run_dir / "forensics.json"
        self.text = ""
        self.qmp = qmp
        self.proc = FakeProc()

    def build_command(self):
        return list(self.argv)

    def start(self):
        pass

    def stop(self):
        pass

    def close(self):
        pass


class DimensionGateTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="fb-pixel-dim-")
        self._argv = sys.argv
        self._session = verify.MachineSession
        self._wait_for_line = verify.wait_for_line

    def tearDown(self):
        sys.argv = self._argv
        verify.MachineSession = self._session
        verify.wait_for_line = self._wait_for_line

    def _run(self, size, content="correct"):
        """Run the real main() with a fake QMP of the given screenshot size."""
        out = os.path.join(self.tmp, "out-%d-%d-%s" % (size[0], size[1], content))
        os.makedirs(out, exist_ok=True)

        def fake_wait_for_line(session, needle, timeout):
            if needle == "FULL_DONE":
                return ("FULL_DONE frame=2 width=%d height=%d stride=%d "
                        "format=0" % (WIDTH, HEIGHT, STRIDE))
            if needle == "RECT_DONE":
                return ("RECT_DONE frame=3 x=%d y=%d w=%d h=%d width=%d height=%d "
                        "stride=%d" % (verify.RECT_X, verify.RECT_Y,
                                       verify.RECT_W, verify.RECT_H,
                                       WIDTH, HEIGHT, STRIDE))
            return ("BATCH_DONE frame=4 n=2 r0=%d,%d,%d,%d r1=%d,%d,%d,%d "
                    "width=%d height=%d stride=%d"
                    % (verify.BAT_X0, verify.BAT_Y0, verify.BAT_W0, verify.BAT_H0,
                       verify.BAT_X1, verify.BAT_Y1, verify.BAT_W1, verify.BAT_H1,
                       WIDTH, HEIGHT, STRIDE))

        qmp = FakeQmp("unused.sock", size=size, content=content)
        verify.wait_for_line = fake_wait_for_line
        verify.MachineSession = lambda profile, *, run_dir, timeout_s=120.0: (
            FakeSession(profile, run_dir=run_dir, timeout_s=timeout_s, qmp=qmp)
        )
        sys.argv = ["fb_pixel_verify.py", "--disk", "unused", "--ovmf", "unused",
                    "--accel", "kvm", "--out", out]
        rc = verify.main()
        results = sorted(pathlib.Path(out).glob("result-*.json"))
        self.assertTrue(results, "no result JSON was written")
        data = json.loads(results[-1].read_text())
        return rc, data

    # ── the negative case: a cropped screenshot must FAIL ──
    def test_cropped_screenshot_fails_with_nonzero_exit(self):
        rc, data = self._run((1, 1))
        self.assertNotEqual(0, rc, "a 1x1 crop of a %dx%d display must not "
                                  "exit 0" % (WIDTH, HEIGHT))
        self.assertEqual("FAIL", data.get("verdict"))
        self.assertFalse(data.get("ok"))
        self.assertEqual([WIDTH, HEIGHT],
                         data["full_dimensions"]["expected"])
        self.assertEqual([1, 1], data["full_dimensions"]["actual"])
        self.assertFalse(data["full_dimensions"]["ok"])
        self.assertEqual([WIDTH, HEIGHT],
                         data["rect_dimensions"]["expected"])
        self.assertEqual([1, 1], data["rect_dimensions"]["actual"])
        self.assertFalse(data["rect_dimensions"]["ok"])
        self.assertTrue(data["fail_reasons"])

    def test_smaller_but_valid_sized_screenshot_fails(self):
        """A crop that is still a sane picture must fail on size alone."""
        rc, data = self._run((640, 480))
        self.assertNotEqual(0, rc)
        self.assertEqual("FAIL", data.get("verdict"))
        self.assertEqual([640, 480], data["full_dimensions"]["actual"])
        self.assertEqual([640, 480], data["rect_dimensions"]["actual"])

    # ── the positive control: the gate must not fail everything ──
    def test_full_size_screenshot_passes(self):
        rc, data = self._run((WIDTH, HEIGHT))
        self.assertEqual(0, rc)
        self.assertEqual("PASS", data.get("verdict"))
        self.assertTrue(data["full_dimensions"]["ok"])
        self.assertTrue(data["rect_dimensions"]["ok"])
        self.assertTrue(data["rect_geometry"]["ok"])
        self.assertEqual(0, data["full"]["mismatches"])
        self.assertEqual(0, data["rect"]["mismatches"])
        self.assertEqual(WIDTH * HEIGHT, data["full"]["pixels"])

    # ── the pixel comparison itself must still be able to fail ──
    def test_full_size_but_wrong_pixels_fails(self):
        rc, data = self._run((WIDTH, HEIGHT), content="old")
        self.assertNotEqual(0, rc)
        self.assertEqual("FAIL", data.get("verdict"))
        self.assertGreater(data["full"]["mismatches"], 0)
        self.assertEqual("the whole screen still shows the OLD frame",
                         data["full"]["kind"])


if __name__ == "__main__":
    import unittest
    unittest.main()
