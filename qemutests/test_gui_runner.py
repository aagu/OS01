#!/usr/bin/env python3
"""Unit tests for the OS01 GUI QEMU suite runner (gui_test.py).

Pure-host tests: never launch real QEMU.
Uses FakeProcessSession and FakeQMP to test positive cases and all
negative modes (missing, echo-only, out-of-order, timeout, crash, etc.)
for SMP=1 and SMP=2.
"""

from __future__ import annotations

import json
import re
import subprocess
import tempfile
import time
import unittest
from pathlib import Path
from types import SimpleNamespace
from typing import Any, Callable, Dict, List, Optional, Tuple
from unittest.mock import patch

TEST_MANIFEST = {
    "id": "test_gui_runner",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": [],
}

ROOT = Path(__file__).resolve().parents[1]

try:
    from qemutests.gui_input_test import (
        MOD_CAPS,
        MOD_LALT,
        MOD_LCTRL,
        MOD_LSHIFT,
        MOD_RALT,
        MOD_RCTRL,
        MOD_RSHIFT,
        MODIFIER_BITS,
        MOUSE_BUTTONS,
        QCODE_PHYSICAL,
        WHEEL_STEP_PX,
    )
except ImportError:  # pragma: no cover - the repo root is on sys.path
    raise

# The characters the fake probe translates (the US ASCII layout).
FAKE_CHARS = {"a": "a", "b": "b", "c": "c", "q": "q", "z": "z", "1": "1"}
FAKE_SHIFTED = {"a": "A", "b": "B", "c": "C", "q": "Q", "z": "Z", "1": "!"}

# Task 12: the WHOLE US layout, so a string can be typed through the
# PS/2 keyboard.  It mirrors the guest's own table
# (kernel/driver/keyboard.c, scancode_tbl).
FAKE_CHARS.update({
    "spc": " ", "minus": "-", "equal": "=", "bracket_left": "[",
    "bracket_right": "]", "backslash": "\\", "semicolon": ";",
    "apostrophe": "'", "grave_accent": "`", "comma": ",", "dot": ".",
    "slash": "/", "ret": "\n",
    "2": "2", "3": "3", "4": "4", "5": "5", "6": "6", "7": "7",
    "8": "8", "9": "9", "0": "0",
    "d": "d", "e": "e", "f": "f", "g": "g", "h": "h", "i": "i",
    "j": "j", "k": "k", "l": "l", "m": "m", "n": "n", "o": "o",
    "p": "p", "r": "r", "s": "s", "t": "t", "u": "u", "v": "v",
    "w": "w", "x": "x", "y": "y",
})
FAKE_SHIFTED.update({
    "spc": " ", "minus": "_", "equal": "+", "bracket_left": "{",
    "bracket_right": "}", "backslash": "|", "semicolon": ":",
    "apostrophe": '"', "grave_accent": "~", "comma": "<", "dot": ">",
    "slash": "?", "ret": "\n",
    "2": "@", "3": "#", "4": "$", "5": "%", "6": "^", "7": "&",
    "8": "*", "9": "(", "0": ")",
    "d": "D", "e": "E", "f": "F", "g": "G", "h": "H", "i": "I",
    "j": "J", "k": "K", "l": "L", "m": "M", "n": "N", "o": "O",
    "p": "P", "r": "R", "s": "S", "t": "T", "u": "U", "v": "V",
    "w": "W", "x": "X", "y": "Y",
})

def fake_printf(fmt: str, args: List[str]) -> str:
    """The fake shell's ``printf``.

    Only the conversions the runner uses are supported: ``%s`` (a string)
    and ``%d`` (an integer).  The escape ``\\n`` becomes a newline: the
    command is typed through the keyboard, so the backslash and the "n"
    are two ordinary characters that the shell's printf turns back into a
    newline.
    """
    out: List[str] = []
    index = 0
    position = 0
    while position < len(fmt):
        char = fmt[position]
        if char == "\\" and position + 1 < len(fmt) and fmt[position + 1] == "n":
            out.append("\n")
            position += 2
            continue
        if char == "%" and position + 1 < len(fmt) and fmt[position + 1] in "sd":
            spec = fmt[position + 1]
            value = args[index] if index < len(args) else ""
            index += 1
            if spec == "d":
                try:
                    value = str(int(value))
                except ValueError:
                    value = "0"
            out.append(value)
            position += 2
            continue
        out.append(char)
        position += 1
    return "".join(out)


# The deferred-newline mechanism's margin, in serial reads: the newline
# is emitted this many reads AFTER the Enter UP edge was processed.
#
# The margin is anchored to the UP EDGE (an event the runner causes),
# not to a tick count that happens to fit today's pump sequence: the
# runner may read the serial stream any number of times before the UP
# edge, and the newline must not move with it.  One read of margin is
# the minimum (the runner's own wait for the newline record); two keeps
# the newline out of reach of ONE extra read between the UP edge and
# that wait, so the newline can never land in a record the runner had
# already seen when it looked at the candidates.
DEFERRED_NEWLINE_OBSERVE_DELAY = 2

# The deferred-newline mechanism's timeline: every probe appends the
# read in which the Enter UP edge was processed and the read in which
# the newline was emitted.  A fixture reads it to PIN the mechanism:
# if the newline could ever land before the UP edge, the fixture has to
# fail LOUDLY instead of silently ceasing to prove anything.
DEFERRED_NEWLINE_TIMELINE: List[Tuple[str, int]] = []

# Fake surfaces
SURFACE_TERMINAL = ("terminal", b"\x00\x00\x00" * (1024 * 768))
# Pure color for fault hold: 0xFF00AA (255, 0, 170)
SURFACE_FAULT_HOLD = ("fault_hold", b"\xff\x00\xaa" * (1024 * 768))
# LVGL GUI: dark background with google blue button
SURFACE_LVGL_GUI = ("lvgl_gui", (b"\x18\x18\x25" * (1024 * 768 // 2) + b"\x1a\x73\xe8" * (1024 * 768 // 2)))


class FakeSurface:
    def __init__(self, width: int = 1024, height: int = 768, pixels: bytes = b""):
        self.width = width
        self.height = height
        if not pixels:
            self.pixels = b"\x00\x00\x00" * (width * height)
        else:
            self.pixels = pixels

    def pixel(self, x: int, y: int) -> Tuple[int, int, int]:
        idx = (y * self.width + x) * 3
        if idx + 2 >= len(self.pixels):
            return (0, 0, 0)
        return (self.pixels[idx], self.pixels[idx + 1], self.pixels[idx + 2])


class FakeQMP:
    def __init__(self, fail_screendump: bool = False, default_surface: Optional[FakeSurface] = None,
                 fail_input: bool = False, fail_transcript: bool = False):
        self.fail_screendump = fail_screendump
        self.fail_input = fail_input
        self.fail_transcript = fail_transcript
        self.default_surface = default_surface or FakeSurface(1024, 768, b"\x00\x00\x00" * (1024 * 768))
        self.screendumps: List[str] = []
        self.current_surface: FakeSurface = self.default_surface
        self.connected = False
        self.closed = False
        # Task 11: every input event that was sent through QMP.
        self.input_events_sent: List[dict] = []
        # The surface never changes (the screenshot mismatch fixture).
        self.stable_surface = False
        # The QMP transcript: the same file the real QmpClient writes.
        self.transcript: Optional[Path] = None
        self._transcript_fp = None

    def connect(self) -> None:
        self.connected = True

    def screendump(self, path: Path) -> FakeSurface:
        if self.fail_screendump:
            raise RuntimeError("simulated QMP screendump failure")
        self.screendumps.append(str(path))
        shot = self.current_surface
        if "_gui" in str(path) and not self.stable_surface:
            self.current_surface = FakeSurface(1024, 768, b"\x00\x00\x00" * (1024 * 768))
        return shot

    def input_events(self, events: List[dict]) -> None:
        """Record the raw input events (the payload contract)."""
        if self.fail_input:
            raise RuntimeError("simulated QMP input-send-event failure")
        for event in events:
            self.input_events_sent.append(event)
        self._record_transcript(events)

    # ── the QMP transcript (the same contract as the real client) ────

    def set_transcript(self, path: Path) -> None:
        if self.fail_transcript:
            # A transcript writer that fails INSIDE: the runner must
            # report the failure, never swallow it (a swallowed error
            # would silently disable the evidence).
            raise AttributeError("simulated transcript writer failure")
        self.close_transcript()
        self.transcript = Path(path)
        try:
            self.transcript.parent.mkdir(parents=True, exist_ok=True)
            # APPEND mode: re-opening the transcript must never destroy
            # the evidence that was already written to it (the same
            # contract as the real QmpClient).
            self._transcript_fp = self.transcript.open("a", encoding="utf-8")
        except OSError:
            self._transcript_fp = None

    def _record_transcript(self, events: List[dict]) -> None:
        if self._transcript_fp is None:
            if self.transcript is None:
                return
            self.set_transcript(self.transcript)
            if self._transcript_fp is None:
                return
        self._transcript_fp.write(
            json.dumps({"command": "input-send-event", "events": events},
                       sort_keys=True) + "\n"
        )
        self._transcript_fp.flush()

    def close_transcript(self) -> None:
        if self._transcript_fp is not None:
            try:
                self._transcript_fp.close()
            except OSError:
                pass
            self._transcript_fp = None

    def close(self) -> None:
        self.close_transcript()
        self.closed = True


class FakeProbe:
    """A host-side simulation of the guest input probe.

    It exists so that the runner's ORCHESTRATION can be exercised on the
    host.  It proves NOTHING about real input: the only proof of real
    input is the QEMU run driven by ``qemutests/gui_test.py``.
    """

    # The probe's widget layout (the same formula the guest uses).
    GAP = 8

    def __init__(self, session: "FakeProcessSession", nonce: str,
                 width: int = 1440, height: int = 900,
                 scenario: str = "interaction"):
        self.session = session
        self.nonce = nonce
        self.width = width
        self.height = height
        # Task 12: which scenario the probe simulates.  The scenarios
        # differ in what ends them: the exit shortcut, the real LVGL
        # fatal, the queue overflow and the loss of the ownership.
        self.scenario = scenario
        self.seq = 0
        self.pid = 4242
        self.click_count = 0
        self.slider = 0
        self.scroll = 0
        self.focus = 1
        self.textarea = b""
        self.textarea2 = b""
        self.physical_key = 0
        self.modifiers = 0
        self.action = -1
        self.sigint_seen = 0
        self.held: Dict[str, int] = {}
        self.pointer = [width // 2, height // 2]
        self.button_down = False
        self.repeat_at: Dict[str, float] = {}
        self.repeat_char: Dict[str, str] = {}
        self.exited = False
        # The status the shell's `wait` reports for this probe.
        self.exit_status = 0
        # The owner scenario: the view was released and the probe stopped
        # stepping.
        self.released = False
        self.step_paused = False
        # The overflow scenario: the number of key edges the ACTIVE queue
        # can take before it overflows (255 usable bytes, two bytes per
        # plain key press).
        self.overflow_at = 256
        self.key_edges = 0
        self.last_state = ""
        # The READY record always comes first.
        self.started = False
        # The scroll room of the scroll container (the guest's content is
        # taller than the box, so the wheel has somewhere to scroll).
        self.scroll_room = 222
        # The fault switches.
        self.fault_stale_nonce = False
        self.fault_drop_key_up = False
        self.fault_caps_reflip = False
        self.fault_right_is_left = False
        self.fault_sticky_modifier = False
        self.fault_sigint = False
        self.fault_pid_change = False
        self.fault_seq_gap = False
        self.fault_no_ready = False
        self.fault_silent = False
        self.fault_no_ack = False
        # Task 11 fix round 1: the fault switches of the new fixtures.
        self.fault_wrong_physical_key = False
        self.fault_textarea_extra = False
        self.fault_wheel_leak = False
        self.fault_no_multiline = False
        self.fault_caps_no_flip = False
        self.fault_wheel_wrong_step = False
        # Task 11 fix round 2: the fault switches of the new fixtures.
        # The stale modifier snapshot (an intermediate STATE record that
        # still carries the PRE-UP modifier snapshot).
        self.fault_stale_modifier = False
        # The modifier whose UP edge emits that stale record.
        self.stale_modifier_key = "ctrl_r"
        # A control character in the one-line textarea.
        self.fault_control_char = False
        # The newline lands in a later record than the Enter edge.
        self.fault_deferred_newline = False
        # Task 12: the new fault switches.
        # The owner probe never answers the RELEASE_VIEW command.
        self.fault_owner_no_release = False
        # The owner probe's RELEASED answer carries a wrong ctl_seq.
        self.fault_owner_wrong_ctl_seq = False
        # The owner probe never detects the loss of the ownership: it
        # keeps running and never ends.
        self.fault_owner_no_loss = False
        # The queue never overflows: the ACTIVE queue swallows every key.
        self.fault_overflow_never = False
        # The upstream lost the key bursts: the guest never sees them.
        self.fault_overflow_dropped = False
        # The overflow is reported with the WRONG errno.
        self.fault_overflow_wrong_errno = False
        # The probe reports a WRONG pointer position.
        self.fault_pointer_wrong = False
        # The fatal probe dies WITHOUT reporting the LVGL assertion.
        self.fault_fatal_no_assert_report = False
        # The guest has seen a pointer event (the position is reported).
        self.pointer_seen = False
        # The lease is NOT held when the process is killed: the keyboard
        # still reaches the shell.
        self.fault_no_lease = False
        # The process that dies with the fatal reports the status 0.
        self.fault_fatal_zero = False
        # The screen recovers, but the PS/2 keyboard never reaches the
        # shell again.
        self.fault_no_ps2_recovery = False
        # The canary's output line never appears: only the command echo.
        self.fault_canary_echo_only = False
        # A held key is never released.
        self.fault_key_not_released = False
        # The second gfx client never reports the acquired marker.
        self.fault_hold_no_acquired = False
        # The old probe's close releases the NEW owner's view.
        self.fault_owner_close_releases = False
        # The deferred newline: the Enter DOWN edge ARMS it and the
        # Enter UP edge SCHEDULES it (see _widget_effect).  The schedule
        # is expressed in serial reads and anchored to the UP edge, so
        # the newline's arrival does not depend on how many reads the
        # runner happened to do before it.
        self._deferred_newline_armed = False
        self._newline_due = 0
        # The serial reads the probe has served.
        self._observe = 0

    # ── the layout ────────────────────────────────────────────────

    def layout(self) -> Dict[str, Tuple[int, int, int, int]]:
        gap = self.GAP
        col_w = max(48, (self.width - 3 * gap) // 2)
        row_h = max(24, (self.height - 6 * gap) // 5)
        return {
            "btn": (gap, gap, col_w, row_h),
            "slider": (gap, gap + row_h + gap, col_w, row_h),
            "scroll": (gap, gap + 2 * (row_h + gap), col_w, 2 * row_h + gap),
            "ta1": (gap, gap + 4 * (row_h + gap), col_w, row_h),
            "ta2": (gap + col_w + gap, gap + 4 * (row_h + gap), col_w, row_h),
        }

    def centre(self, name: str) -> Tuple[int, int]:
        x0, y0, w, h = self.layout()[name]
        return x0 + w // 2, y0 + h // 2

    def _over(self, name: str) -> bool:
        x0, y0, w, h = self.layout()[name]
        return x0 <= self.pointer[0] < x0 + w and y0 <= self.pointer[1] < y0 + h

    # ── the protocol ──────────────────────────────────────────────

    def emit(self, phase: str, fields: str = "") -> None:
        self.seq += 1
        seq = self.seq
        if self.fault_seq_gap:
            seq += 3
        nonce = self.nonce
        if self.fault_stale_nonce:
            nonce = "deadbeef"
        text = f"\n[gui-input] nonce={nonce} seq={seq} phase={phase}"
        if fields:
            text += " " + fields
        text += "\n"
        self.session._text += text

    def state_fields(self) -> str:
        # The pointer position the guest would report.  A fault makes it
        # WRONG: the runner must reject it.
        px, py = self.pointer
        if self.fault_pointer_wrong:
            px += 1
        return (
            f"click_count={self.click_count:08x} "
            f"slider={self.slider & 0xFFFFFFFF:08x} "
            f"scroll={self.scroll & 0xFFFFFFFF:08x} "
            f"focus={self.focus:02x} "
            f"textarea={self.textarea.hex()} "
            f"textarea2={self.textarea2.hex()} "
            f"physical_key={self.physical_key} "
            f"modifiers={self.modifiers} "
            f"action={self.action} "
            f"sigint_seen={self.sigint_seen} "
            f"text_trunc=0 "
            f"pointer_x={px & 0xFFFFFFFF:08x} "
            f"pointer_y={py & 0xFFFFFFFF:08x} "
            f"pointer_seen={1 if self.pointer_seen else 0}"
        )

    def emit_state_if_changed(self) -> None:
        if self.exited or self.fault_silent or not self.started:
            return
        fields = self.state_fields()
        if fields != self.last_state:
            self.emit("STATE", fields)
            self.last_state = fields

    def start(self) -> None:
        if self.fault_no_ready:
            # The probe printed only its command echo: there is no READY
            # record, and the echo is not a protocol record either.
            self.session._text += (
                f"/bin/test_gui_input --nonce {self.nonce} "
                f"--scenario interaction\n"
            )
            return
        x0, y0, w, h = self.layout()["btn"]
        centres = {name: self.centre(name) for name in self.layout()}
        self.emit(
            "READY",
            f"pid={self.pid} width={self.width} height={self.height} "
            f"btn_x={centres['btn'][0]} btn_y={centres['btn'][1]} "
            f"slider_x={centres['slider'][0]} slider_y={centres['slider'][1]} "
            f"scroll_x={centres['scroll'][0]} scroll_y={centres['scroll'][1]} "
            f"ta1_x={centres['ta1'][0]} ta1_y={centres['ta1'][1]} "
            f"ta2_x={centres['ta2'][0]} ta2_y={centres['ta2'][1]}",
        )
        self.started = True
        self.emit_state_if_changed()

    def answer_control(self, ctl_seq: int, command: str) -> None:
        if self.fault_no_ack:
            # The control channel answers with a state instead of an
            # acknowledgement: the command is never confirmed.
            fields = self.state_fields()
            self.emit("STATE", fields)
            self.last_state = fields
            return
        pid = self.pid + 1 if self.fault_pid_change else self.pid
        # The overflow probe never dispatches: its raw pump is off.
        raw_pump = 0 if self.scenario == "overflow" else 1
        if self.scenario == "owner" and command == "RELEASE_VIEW":
            if self.fault_owner_no_release:
                # The probe never answers: the control barrier expires.
                return
            if self.fault_owner_wrong_ctl_seq:
                ctl_seq = ctl_seq + 1000
            # The owner releases the view and stops stepping.
            self.released = True
            self.step_paused = True
            self.emit("RELEASED",
                      f"ctl_seq={ctl_seq} pid={pid} command={command} raw_pump=0")
            return
        if self.scenario == "owner" and command == "RESUME_STEP":
            self.emit("ACK",
                      f"ctl_seq={ctl_seq} pid={pid} command={command} raw_pump=1")
            if self.fault_owner_no_loss:
                # The owner never notices the loss: the probe keeps
                # running and never ends.
                return
            # The step resumes and the ownership loss is detected.
            self.exit(result="PASS", exit_code=1, detail="owner_loss_detected")
            return
        self.emit("ACK",
                  f"ctl_seq={ctl_seq} pid={pid} command={command} raw_pump={raw_pump}")
        if command == "SNAPSHOT":
            # The guest answers a SNAPSHOT with an unconditional STATE.
            fields = self.state_fields()
            self.emit("STATE", fields)
            self.last_state = fields

    def exit(self, result: str = "PASS", exit_code: int = 0,
             detail: str = "interaction_complete") -> None:
        self.exited = True
        self.exit_status = exit_code
        self.session._probe_died(self)
        self.emit(
            "EXIT",
            f"result={result} exit_code={exit_code} detail={detail} "
            f"textarea={self.textarea.hex()} textarea2={self.textarea2.hex()} "
            f"click_count={self.click_count:08x} focus={self.focus:02x} "
            f"sigint_seen={self.sigint_seen} ctl_acks=0 progress_acks=0 "
            f"recorded_bytes={len(self.textarea)} text_trunc=0",
        )

    # ── the input handling ────────────────────────────────────────

    def handle(self, event: dict) -> None:
        if self.exited:
            return
        kind = event.get("type")
        data = event.get("data") or {}
        if kind == "key":
            self._key(data)
        elif kind == "rel":
            axis = data.get("axis")
            value = int(data.get("value", 0))
            if axis == "x":
                self.pointer[0] = max(0, min(self.width - 1, self.pointer[0] + value))
            elif axis == "y":
                self.pointer[1] = max(0, min(self.height - 1, self.pointer[1] + value))
            else:
                return
            self.pointer_seen = True
            if self.button_down:
                self._update_slider()
        elif kind == "btn":
            self.pointer_seen = True
            self._button(data)

    def _key(self, data: dict) -> None:
        down = bool(data.get("down"))
        qcode = (data.get("key") or {}).get("data")
        if qcode is None:
            return
        if self.fault_drop_key_up and not down and qcode == "a":
            # The key-up never reaches the guest.
            return
        if down and qcode in self.held:
            # A repeated make is not a new edge for the guest.
            if qcode == "caps_lock" and self.fault_caps_reflip:
                self.modifiers ^= MOD_CAPS
                self.emit_state_if_changed()
            return
        bit = MODIFIER_BITS.get(qcode)
        if bit is not None and self.fault_right_is_left:
            if qcode == "shift_r":
                bit = MOD_LSHIFT
            elif qcode == "ctrl_r":
                bit = MOD_LCTRL
            elif qcode == "alt_r":
                bit = MOD_LALT
        if down:
            self.held[qcode] = QCODE_PHYSICAL.get(qcode, 0)
            if qcode == "caps_lock":
                if not self.fault_caps_no_flip:
                    self.modifiers ^= MOD_CAPS
            elif bit:
                self.modifiers |= bit
        else:
            self.held.pop(qcode, None)
            self.repeat_at.pop(qcode, None)
            self.repeat_char.pop(qcode, None)
            if bit:
                if self.fault_sticky_modifier:
                    pass
                else:
                    if (self.fault_stale_modifier
                            and qcode == self.stale_modifier_key):
                        # The guest emits an intermediate STATE record that
                        # still carries the PRE-UP modifier snapshot: the
                        # record is produced BEFORE the guest processed the
                        # UP edge, so it is still pending when the runner's
                        # next wait runs -- and the runner's model has
                        # already cleared the bit.
                        self.emit("STATE", self.state_fields())
                    self.modifiers &= ~bit
        if (down and qcode == "c" and self.fault_sigint
                and self.modifiers & (MOD_LCTRL | MOD_RCTRL)):
            # The guest's TTY delivered a SIGINT to the lease holder.
            self.sigint_seen = 1
        if (down and qcode == "c" and self.fault_control_char
                and self.modifiers & (MOD_LCTRL | MOD_RCTRL)
                and self.focus == 4):
            # The guest's TTY wrote a control character into the one-line
            # textarea: the 3b evidence ("textarea without control
            # characters") is broken.
            self.textarea += b"\x01"
        self.physical_key = QCODE_PHYSICAL.get(qcode, 0)
        if self.fault_wrong_physical_key and qcode == "z":
            # The guest reports a physical identity that is not the key the
            # runner injected: the native physical identity is load-bearing.
            # Only the LAST typed key is affected, so the fixture is
            # specific: every other edge is still reported correctly.
            self.physical_key = 0xEE
        self.action = 0 if down else 1
        self._widget_effect(qcode, down)
        if down:
            char = self._codepoint(qcode)
            if char:
                self.repeat_char[qcode] = char
                self.repeat_at[qcode] = time.monotonic() + self.session.repeat_first
        if down and qcode == "q" and (self.modifiers & (MOD_LCTRL | MOD_RCTRL)):
            if self.scenario in ("interaction", "isolation", "crash"):
                # The guest reports the state of the exit shortcut and
                # then the EXIT record.
                self.emit_state_if_changed()
                detail = {
                    "interaction": "interaction_complete",
                    "isolation": "isolation_complete",
                    "crash": "crash_complete",
                }[self.scenario]
                self.exit(detail=detail)
                return
            # The other scenarios do not honour the exit shortcut.
            self.emit_state_if_changed()
            return
        if down and qcode == "f12" and self.scenario == "fatal":
            # The real LVGL assertion: the trigger record comes first (it
            # is distinguishable from the ordinary STATE records by its
            # "fatal_trigger=1" field), then the process dies with the
            # status 1 and emits NO exit record.
            self.emit("STATE", self.state_fields() + " fatal_trigger=1")
            if not self.fault_fatal_no_assert_report:
                # The POSITIVE evidence that the LVGL assertion fired: the
                # probe's own assertion handler reports it before it dies.
                self.emit("STATE", self.state_fields() + " lvgl_assert=1")
            self.exited = True
            self.exit_status = 0 if self.fault_fatal_zero else 1
            self.session._probe_died(self)
            return
        if self.scenario == "overflow":
            # The overflow probe never dispatches: the ACTIVE queue only
            # fills up.  When it is full, the guest reports the latched
            # errno and dies.
            self.key_edges += 1
            if not self.fault_overflow_dropped and \
                    not self.fault_overflow_never and \
                    self.key_edges >= self.overflow_at:
                errno = 28 if self.fault_overflow_wrong_errno else 75
                self.exited = True
                self.exit_status = 1
                self.session._probe_died(self)
                self.emit("ERROR",
                          f"errno={errno} detail=input_dispatch")
                return
        self.emit_state_if_changed()

    def _codepoint(self, qcode: str) -> str:
        if self.modifiers & (MOD_LCTRL | MOD_RCTRL | MOD_LALT | MOD_RALT):
            return ""
        base = FAKE_CHARS.get(qcode)
        if base is None:
            return ""
        shift = bool(self.modifiers & (MOD_LSHIFT | MOD_RSHIFT))
        caps = bool(self.modifiers & MOD_CAPS)
        if base.isalpha():
            return base.upper() if (shift ^ caps) else base
        return FAKE_SHIFTED.get(qcode, base) if shift else base

    def _widget_effect(self, qcode: str, down: bool) -> None:
        if qcode == "ret" and not down and self._deferred_newline_armed:
            # The Enter UP edge: the deferred newline is SCHEDULED here.
            # The schedule is anchored to this edge (and not to a tick
            # count that would have to be re-tuned for every change in
            # the runner's read pattern), so the newline always lands in
            # a record that comes AFTER the Enter edges.
            self._deferred_newline_armed = False
            self._newline_due = self._observe + DEFERRED_NEWLINE_OBSERVE_DELAY
            DEFERRED_NEWLINE_TIMELINE.append(("enter_up", self._observe))
            return
        if qcode == "tab" and down:
            order = (1, 2, 3, 4, 5)
            back = bool(self.modifiers & (MOD_LSHIFT | MOD_RSHIFT))
            index = order.index(self.focus) if self.focus in order else 0
            self.focus = order[(index - 1) % len(order)] if back else order[(index + 1) % len(order)]
            return
        if self.focus not in (4, 5):
            return
        if qcode == "backspace" and down:
            target = self.textarea if self.focus == 4 else self.textarea2
            if target:
                target = target[:-1]
                if self.focus == 4:
                    self.textarea = target
                else:
                    self.textarea2 = target
            return
        if qcode == "ret" and down:
            # LVGL maps the Enter key to LV_KEY_ENTER (0x0a).  In one-line
            # mode it reports LV_EVENT_READY and inserts nothing; in
            # multi-line mode it inserts the newline.  The second textarea
            # is the multi-line one.
            if self.focus == 5 and not self.fault_no_multiline:
                if self.fault_deferred_newline:
                    # The newline lands in a LATER record than the Enter
                    # edge: the guest reports the Enter DOWN record, then
                    # the Enter UP record, and only then the record that
                    # carries the newline.  A step that reads "the latest
                    # STATE" instead of waiting for the newline would
                    # miss it.  The DOWN edge only ARMS the mechanism;
                    # the UP edge schedules it (see _widget_effect).
                    self._deferred_newline_armed = True
                else:
                    self.textarea2 += b"\x0a"
            return
        char = self._codepoint(qcode)
        if char and down:
            if self.focus == 4:
                self.textarea += char.encode()
                if self.fault_textarea_extra and qcode == "z":
                    # The guest keeps a byte the runner never typed: only
                    # an EXACT comparison can see it.
                    self.textarea += b"X"
            else:
                self.textarea2 += char.encode()

    def _button(self, data: dict) -> None:
        down = bool(data.get("down"))
        button = data.get("button")
        if button in ("wheel-up", "wheel-down"):
            # The wheel is a button; one detent scrolls the container under
            # the pointer by exactly one step.
            if down:
                self._wheel(button)
            return
        if button != "left":
            return
        if down and not self.button_down:
            self.button_down = True
            # LVGL's click-to-focus: the pressed widget takes the focus.
            for name, widget in (("btn", 1), ("slider", 2), ("scroll", 3),
                                 ("ta1", 4), ("ta2", 5)):
                if self._over(name):
                    self.focus = widget
                    break
            self._update_slider()
        elif not down and self.button_down:
            self.button_down = False
            if self._over("btn"):
                self.click_count += 1
            self._update_slider()

    def _wheel(self, button: str) -> None:
        """One wheel detent on the container under the pointer.

        The guest's sign convention: a wheel-down is a POSITIVE detent (the
        content scrolls down, so the scroll offset grows), a wheel-up is a
        NEGATIVE one (the content scrolls up, so the offset shrinks).
        """
        if not self._over("scroll"):
            return
        step = WHEEL_STEP_PX // 2 if self.fault_wheel_wrong_step else WHEEL_STEP_PX
        if button == "wheel-down":
            self.scroll = min(self.scroll + step, self.scroll_room)
        else:
            self.scroll = max(self.scroll - step, 0)
        if self.fault_wheel_leak:
            # The wheel leaks into the click counter.  The click counter is
            # the right target: it is the ONLY field the later checks
            # compare RELATIVE to the value they read before their own
            # click, so only the wheel's own state comparison can witness
            # this leak.  (A focus or a textarea leak would be caught by
            # an EARLIER check -- the click step times out waiting for the
            # click counter to advance -- so the fixture would not witness
            # the wheel's own comparison at all.)
            self.click_count += 1

    def _update_slider(self) -> None:
        if not self._over("slider"):
            return
        x0, y0, w, h = self.layout()["slider"]
        value = max(0, min(100, (self.pointer[0] - x0) * 100 // w))
        self.slider = value

    def begin_observe(self) -> None:
        """One serial read: the probe's read counter advances.

        The counter is the fake's clock.  The deferred newline's schedule
        is expressed in reads, so it does not depend on wall-clock time
        nor on how many reads the runner happened to do first.
        """
        self._observe += 1

    def maybe_repeat(self) -> None:
        """The guest's software repeat (first 400 ms, then every 40 ms)."""
        if self._newline_due and self._observe >= self._newline_due:
            # The deferred newline: the schedule that the Enter UP edge
            # started has run out, so the record that carries the newline
            # arrives after the Enter edges.
            self._newline_due = 0
            self.textarea2 += b"\x0a"
            DEFERRED_NEWLINE_TIMELINE.append(("newline", self._observe))
            self.emit_state_if_changed()
        now = time.monotonic()
        for qcode, deadline in list(self.repeat_at.items()):
            char = self.repeat_char.get(qcode)
            if not char or now < deadline:
                continue
            self.repeat_at[qcode] = now + self.session.repeat_interval
            if self.focus == 4:
                self.textarea += char.encode()
            elif self.focus == 5:
                self.textarea2 += char.encode()
            self.emit_state_if_changed()


class FakeProcessSession:
    """Mock ProcessSession simulating guest shell and command outputs."""

    def __init__(
        self,
        argv: List[str],
        run_dir: Path,
        timeout_s: float = 60.0,
        writable_stdin: bool = True,
        initial_text: str = "# ",
        boot_hang: bool = False,
        panic_on_observe: bool = False,
        probe_fault_stale_nonce: bool = False,
        probe_fault_drop_key_up: bool = False,
        probe_fault_caps_reflip: bool = False,
        probe_fault_right_is_left: bool = False,
        probe_fault_sticky_modifier: bool = False,
        probe_fault_sigint: bool = False,
        probe_fault_pid_change: bool = False,
        probe_fault_seq_gap: bool = False,
        probe_fault_no_ready: bool = False,
        probe_fault_silent: bool = False,
        probe_fault_no_ack: bool = False,
        probe_fault_no_ppid: bool = False,
        probe_fault_wrong_physical_key: bool = False,
        probe_fault_textarea_extra: bool = False,
        probe_fault_wheel_leak: bool = False,
        probe_fault_no_multiline: bool = False,
        probe_fault_caps_no_flip: bool = False,
        probe_fault_wheel_wrong_step: bool = False,
        probe_fault_pointer_wrong: bool = False,
        probe_fault_fatal_no_assert_report: bool = False,
        probe_fault_terminal_red: bool = False,
        probe_fault_stale_modifier: bool = False,
        probe_fault_control_char: bool = False,
        probe_fault_deferred_newline: bool = False,
        # Task 12: the new negative fixtures' fault switches.
        probe_fault_owner_no_ebusy: bool = False,
        probe_fault_owner_no_release: bool = False,
        probe_fault_owner_wrong_ctl_seq: bool = False,
        probe_fault_owner_no_loss: bool = False,
        probe_fault_overflow_never: bool = False,
        probe_fault_overflow_dropped: bool = False,
        probe_fault_overflow_wrong_errno: bool = False,
        probe_fault_no_lease: bool = False,
        probe_fault_fatal_zero: bool = False,
        probe_fault_no_ps2_recovery: bool = False,
        probe_fault_canary_echo_only: bool = False,
        probe_fault_key_not_released: bool = False,
        probe_fault_hold_no_acquired: bool = False,
        probe_fault_owner_close_releases: bool = False,
        probe_fault_owner_still_holds: bool = False,
        probe_fault_leak_after_lease: bool = False,
        probe_fault_owner_screen_stays_gui: bool = False,
        hang_after_probe: bool = False,
    ):
        self._argv = list(argv)
        self._run_dir = run_dir
        self._timeout_s = timeout_s
        self._writable_stdin = writable_stdin
        self._text = "" if boot_hang else initial_text
        self._cursor = 0
        self._sent_cmds: List[str] = []
        self._timed_out = False
        self._panic_on_observe = panic_on_observe
        self.active_hold_pid: Optional[int] = None
        self.next_pid = 42

        # Configuration hooks for negative testing
        self.canary_echo_only = False
        self.smoke_fail = False
        self.smoke_timeout = False
        self.normal_exit_rc = 0
        self.normal_exit_hang = False
        self.wait_quit_hang = False
        self.wait_quit_rc = 0
        self.busy_no_ebusy = False
        self.hold_fail_acquire = False
        self.fatal_rc = 1
        self.fatal_no_acquire = False

        # Task 11: the guest input probe simulation.
        self.probe: Optional[FakeProbe] = None
        self.shell_pid = 30
        self.terminal_pid = 20
        self.terminal_birth = "7"
        self.terminal_restarted = False
        self.repeat_first = 0.4
        self.repeat_interval = 0.04
        self._probe_events_consumed = 0
        # The fault switches (the negative fixtures).
        self.probe_fault_stale_nonce = probe_fault_stale_nonce
        self.probe_fault_drop_key_up = probe_fault_drop_key_up
        self.probe_fault_caps_reflip = probe_fault_caps_reflip
        self.probe_fault_right_is_left = probe_fault_right_is_left
        self.probe_fault_sticky_modifier = probe_fault_sticky_modifier
        self.probe_fault_sigint = probe_fault_sigint
        self.probe_fault_pid_change = probe_fault_pid_change
        self.probe_fault_seq_gap = probe_fault_seq_gap
        self.probe_fault_no_ready = probe_fault_no_ready
        self.probe_fault_silent = probe_fault_silent
        self.probe_fault_no_ack = probe_fault_no_ack
        self.probe_fault_no_ppid = probe_fault_no_ppid
        self.probe_fault_wrong_physical_key = probe_fault_wrong_physical_key
        self.probe_fault_textarea_extra = probe_fault_textarea_extra
        self.probe_fault_wheel_leak = probe_fault_wheel_leak
        self.probe_fault_no_multiline = probe_fault_no_multiline
        self.probe_fault_caps_no_flip = probe_fault_caps_no_flip
        self.probe_fault_wheel_wrong_step = probe_fault_wheel_wrong_step
        self.probe_fault_pointer_wrong = probe_fault_pointer_wrong
        self.probe_fault_fatal_no_assert_report = probe_fault_fatal_no_assert_report
        self.probe_fault_terminal_red = probe_fault_terminal_red
        self.probe_fault_stale_modifier = probe_fault_stale_modifier
        self.probe_fault_control_char = probe_fault_control_char
        self.probe_fault_deferred_newline = probe_fault_deferred_newline
        # Task 12: the new fault switches.
        self.probe_fault_owner_no_ebusy = probe_fault_owner_no_ebusy
        self.probe_fault_owner_no_release = probe_fault_owner_no_release
        self.probe_fault_owner_wrong_ctl_seq = probe_fault_owner_wrong_ctl_seq
        self.probe_fault_owner_no_loss = probe_fault_owner_no_loss
        self.probe_fault_overflow_never = probe_fault_overflow_never
        self.probe_fault_overflow_dropped = probe_fault_overflow_dropped
        self.probe_fault_overflow_wrong_errno = probe_fault_overflow_wrong_errno
        self.probe_fault_no_lease = probe_fault_no_lease
        self.probe_fault_fatal_zero = probe_fault_fatal_zero
        self.probe_fault_no_ps2_recovery = probe_fault_no_ps2_recovery
        self.probe_fault_canary_echo_only = probe_fault_canary_echo_only
        self.probe_fault_key_not_released = probe_fault_key_not_released
        self.probe_fault_hold_no_acquired = probe_fault_hold_no_acquired
        self.probe_fault_owner_close_releases = probe_fault_owner_close_releases
        self.probe_fault_owner_still_holds = probe_fault_owner_still_holds
        self.probe_fault_leak_after_lease = probe_fault_leak_after_lease
        self.probe_fault_owner_screen_stays_gui = probe_fault_owner_screen_stays_gui
        # The console TTY's own state (the PS/2 keyboard path).
        self._tty_line = ""
        self._tty_mods = 0
        # The shadow of the TTY's line while the lease owns the keyboard:
        # the characters are not executed, but the last completed line is
        # kept so that a fault can replay it after the lease ended.
        self._shadow_line = ""
        self._shadow_last = ""
        # The status the shell's `wait` reports for the background probe.
        self.probe_exit_status = 0
        # The "a held key is never released" fault is armed by a KILL: a
        # key that was held when the process died must stay held.  It is
        # not armed before the kill, so it cannot disturb the other
        # scenarios.
        self._key_stuck = False
        # The modifier bits that were held at the kill: only those stay
        # held, a modifier that is pressed afterwards behaves normally.
        self._stuck_mods = 0
        # The files that exist in the guest's filesystem.
        self._files: set = set()
        # The session's hard deadline: the real ProcessSession kills the
        # child when the budget is spent, and the fake emulates that.
        self._deadline = time.monotonic() + float(timeout_s)
        # The guest stops answering once the probe has started.
        self.hang_after_probe = hang_after_probe

        self.qmp: Optional[FakeQMP] = None

    @property
    def text(self) -> str:
        return self._text

    @property
    def argv(self) -> List[str]:
        return list(self._argv)

    @property
    def run_dir(self) -> Path:
        return self._run_dir

    @property
    def timed_out(self) -> bool:
        return self._timed_out

    def start(self) -> None:
        pass

    def send(self, data: bytes) -> None:
        cmd_str = data.decode("utf-8", errors="replace")
        self._sent_cmds.append(cmd_str)
        self._handle_command(cmd_str)

    def _handle_command(self, cmd_str: str) -> None:
        # 0a. Task 11: the /proc status block (the terminal identity).
        if "cat /proc/" in cmd_str:
            m_proc = re.search(r"cat /proc/(\d+)/status", cmd_str)
            begin = end = ""
            for mark in re.findall(r"__(?:TSTART|TEND)_\w+__", cmd_str):
                if "TSTART" in mark:
                    begin = mark
                else:
                    end = mark
            self._text += cmd_str + "\n"
            self._text += f"{begin}\n{self._status_block(int(m_proc.group(1)))}{end}\n"
            return

        # 1. Handshake canary: printf '__SHELL_%s__\n' <nonce>
        m_canary = re.search(r"printf '__SHELL_%s__\\n' (\w+)", cmd_str)
        if m_canary:
            nonce = m_canary.group(1)
            # Echo always happens on terminal
            self._text += f"printf '__SHELL_%s__\\n' {nonce}\n"
            if not self.canary_echo_only:
                self._text += f"__SHELL_{nonce}__\n# "
            return

        # Direct background command: /bin/test_gui_fault --hold &
        if "/bin/test_gui_fault --hold" in cmd_str and not re.search(r"printf '__EXIT_", cmd_str):
            self._text += f"{cmd_str}\n"
            if not self.hold_fail_acquire:
                self.active_hold_pid = self.next_pid
                self.next_pid += 1
                if self.qmp:
                    self.qmp.current_surface = FakeSurface(1024, 768, b"\xff\x00\xaa" * (1024 * 768))
                self._text += f"[gui-fault] acquired pid={self.active_hold_pid} mode=hold\n# "
            return

        # Direct kill without exit code
        if "kill" in cmd_str and not re.search(r"printf '__EXIT_", cmd_str):
            m_kill = re.search(r"kill(?: -9)? (\d+)", cmd_str)
            if m_kill:
                kpid = int(m_kill.group(1))
                self.active_hold_pid = None
                if self.qmp:
                    self.qmp.current_surface = self._terminal_surface()
                self._text += f"task {kpid} killed by signal 9\n# "
            return

        # Direct /bin/test_lvgl --wait
        if "/bin/test_lvgl --wait" in cmd_str and not re.search(r"printf '__EXIT_", cmd_str):
            self._text += f"{cmd_str}\n"
            if self.qmp:
                self.qmp.current_surface = FakeSurface(1024, 768, b"\x18\x18\x25" * (1024 * 768))
            self._text += (
                "[test_lvgl] Starting LVGL v9.5.0 showcase...\n"
                "[test_lvgl] Interactive mode: Press 'q' or ESC to exit...\n"
            )
            return

        # 2. General command with exit code:
        # [<cmd>\n]printf '__EXIT_%s_%d__\n' <nonce> $?
        m_cmd = re.search(r"^(.*?)(?:\n|^)printf '__EXIT_%s_%d__\\n' (\w+) \$\?", cmd_str, re.DOTALL)
        if m_cmd:
            body = m_cmd.group(1).strip()
            nonce = m_cmd.group(2)
            self._text += f"{body}\n"

            # Parse command
            if "/bin/test_lvgl --smoke" in body or "/bin/test_lvgl smoke" in body:
                if self.smoke_timeout:
                    # Timeout: no exit code emitted
                    return
                if self.smoke_fail:
                    self._text += "ASSERTION FAILED: check failed\n"
                    self._text += f"printf '__EXIT_%s_%d__\\n' {nonce} 1\n__EXIT_{nonce}_1__\n# "
                else:
                    self._text += (
                        "[test_lvgl] Starting LVGL v9.5.0 smoke test...\n"
                        "[TEST PASS] LVGL compatibility smoke test succeeded.\n"
                    )
                    self._text += f"printf '__EXIT_%s_%d__\\n' {nonce} 0\n__EXIT_{nonce}_0__\n# "

            elif "/bin/test_lvgl --wait" in body:
                if self.qmp:
                    self.qmp.current_surface = FakeSurface(1024, 768, b"\x18\x18\x25" * (1024 * 768))
                self._text += (
                    "[test_lvgl] Starting LVGL v9.5.0 showcase...\n"
                    "[test_lvgl] Interactive mode: Press 'q' or ESC to exit...\n"
                )
                # Does not emit exit code until 'q' is received
                self._pending_wait_nonce = nonce

            elif "/bin/test_lvgl" in body and "--wait" not in body and "--smoke" not in body and "smoke" not in body:
                if self.active_hold_pid is not None or self._owner_probe_holds():
                    # Busy owner case
                    if self.busy_no_ebusy or (
                            self.probe_fault_owner_no_ebusy
                            and self._owner_probe_holds()):
                        # The fault is scoped to the OWNER PROBE: it models
                        # the Task 12 handover, not the GUI-1 busy case.
                        self._text += f"printf '__EXIT_%s_%d__\\n' {nonce} 0\n__EXIT_{nonce}_0__\n# "
                    else:
                        self._text += (
                            "[test_lvgl] display busy (another GUI active); exiting\n"
                        )
                        self._text += f"printf '__EXIT_%s_%d__\\n' {nonce} 1\n__EXIT_{nonce}_1__\n# "
                else:
                    # Normal run
                    if self.qmp:
                        self.qmp.current_surface = FakeSurface(1024, 768, b"\x18\x18\x25" * (1024 * 768))
                    if self.normal_exit_hang:
                        return
                    self._text += (
                        "[test_lvgl] Starting LVGL v9.5.0 showcase...\n"
                        "[test_lvgl] Memory pool: total=4186392, free=4154000, used_pct=1%\n"
                        "[TEST PASS] LVGL compatibility smoke test succeeded.\n"
                    )
                    self._text += f"printf '__EXIT_%s_%d__\\n' {nonce} {self.normal_exit_rc}\n__EXIT_{nonce}_{self.normal_exit_rc}__\n# "

            elif "/bin/test_gui_fault --hold" in body:
                if self.hold_fail_acquire:
                    self._text += f"printf '__EXIT_%s_%d__\\n' {nonce} 1\n__EXIT_{nonce}_1__\n# "
                elif self.probe_fault_hold_no_acquired and \
                        self._owner_probe_holds():
                    # Task 12: the second gfx client never reports the
                    # acquired marker.
                    self._text += f"{body}\n"
                    self._text += f"printf '__EXIT_%s_%d__\\n' {nonce} 0\n__EXIT_{nonce}_0__\n# "
                elif self.probe_fault_owner_still_holds and \
                        self._owner_probe_holds():
                    # Task 12: the old owner still holds the view: the
                    # second client is refused with EBUSY.
                    self._text += f"{body}\n"
                    self._text += (
                        "[gui-fault] display busy (another GUI active); exiting\n"
                    )
                    self._text += f"printf '__EXIT_%s_%d__\\n' {nonce} 1\n__EXIT_{nonce}_1__\n# "
                else:
                    self.active_hold_pid = self.next_pid
                    self.next_pid += 1
                    if self.qmp:
                        self.qmp.current_surface = FakeSurface(1024, 768, b"\xff\x00\xaa" * (1024 * 768))
                    self._text += f"[gui-fault] acquired pid={self.active_hold_pid} mode=hold\n"
                    self._text += f"printf '__EXIT_%s_%d__\\n' {nonce} 0\n__EXIT_{nonce}_0__\n# "

            elif "/bin/test_gui_fault --oom" in body:
                if self.fatal_no_acquire:
                    self._text += f"printf '__EXIT_%s_%d__\\n' {nonce} 2\n__EXIT_{nonce}_2__\n# "
                else:
                    oom_pid = self.next_pid
                    self.next_pid += 1
                    if self.qmp:
                        self.qmp.current_surface = FakeSurface(1024, 768, b"\xff\x00\xaa" * (1024 * 768))
                    self._text += f"[gui-fault] acquired pid={oom_pid} mode=oom\n"
                    # Fatal exit
                    if self.qmp:
                        self.qmp.current_surface = self._terminal_surface()
                    self._text += f"printf '__EXIT_%s_%d__\\n' {nonce} {self.fatal_rc}\n__EXIT_{nonce}_{self.fatal_rc}__\n# "

            elif "/bin/test_gui_input" in body:
                # Task 11: the guest input probe.
                m_probe = re.search(r"--nonce ([0-9a-f]+) --scenario (\w+)", body)
                self._text += f"{body}\n"
                if m_probe:
                    self._start_probe(m_probe.group(1), m_probe.group(2))
                self._text += f"printf '__EXIT_%s_%d__\\n' {nonce} 0\n__EXIT_{nonce}_0__\n# "

            elif "gui-input-" in body and ".ctl" in body:
                # Task 11: the control-file channel.
                self._text += f"{body}\n"
                m_ctl = re.search(r"nonce=(\w+) ctl_seq=(\d+) command=(\w+)", body)
                if m_ctl and self.probe is not None:
                    self.probe.answer_control(int(m_ctl.group(2)), m_ctl.group(3))
                self._text += f"printf '__EXIT_%s_%d__\\n' {nonce} 0\n__EXIT_{nonce}_0__\n# "

            elif body.strip() == "echo $$":
                # Task 11: the shell's own pid.
                self._text += f"{body}\n{self.shell_pid}\n"
                self._text += f"printf '__EXIT_%s_%d__\\n' {nonce} 0\n__EXIT_{nonce}_0__\n# "

            elif body.strip().startswith("echo "):
                # Task 12: an echo, with or without a redirect.  The
                # redirect creates the file: that is how the leak probe
                # would leave its mark.
                args = body.strip()[5:].split()
                redirect = None
                if ">" in args:
                    index = args.index(">")
                    redirect = args[index + 1] if index + 1 < len(args) else None
                    args = args[:index]
                self._text += f"{body}\n"
                if redirect:
                    self._files.add(redirect)
                else:
                    self._text += " ".join(args) + "\n"
                self._text += f"printf '__EXIT_%s_%d__\\n' {nonce} 0\n__EXIT_{nonce}_0__\n# "

            elif body.strip().startswith("test "):
                # Task 12: the file and the process checks.
                rc = self._run_test(body.strip())
                self._text += f"printf '__EXIT_%s_%d__\\n' {nonce} {rc}\n__EXIT_{nonce}_{rc}__\n# "

            elif body.strip().startswith("rm "):
                # Task 12: the scenario removes its own temp file.
                for path in body.strip().split()[1:]:
                    if path.startswith("-"):
                        continue
                    self._files.discard(path)
                self._text += f"{body}\n"
                self._text += f"printf '__EXIT_%s_%d__\\n' {nonce} 0\n__EXIT_{nonce}_0__\n# "

            elif body.strip().startswith("wait "):
                # Task 12: the background job's own exit status.  The
                # real shell BLOCKS until the job exits, so the pending
                # input events are processed first: the F12 that killed
                # the probe must be seen before the status is read.
                self._advance_probe()
                m_wait = re.search(r"wait (\d+)", body)
                status = 0
                if m_wait:
                    pid = int(m_wait.group(1))
                    if self.probe is not None and self.probe.pid == pid:
                        status = self.probe_exit_status
                self._text += f"printf '__EXIT_%s_%d__\\n' {nonce} {status}\n__EXIT_{nonce}_{status}__\n# "

            elif "kill -9" in body or "kill" in body:
                m_kill = re.search(r"kill(?: -9)? (\d+)", body)
                if m_kill:
                    kpid = int(m_kill.group(1))
                    if self.active_hold_pid == kpid:
                        self.active_hold_pid = None
                        if self.qmp and not self._screen_stays_gui():
                            self.qmp.current_surface = self._terminal_surface()
                        self._text += f"task {kpid} killed by signal 9\n"
                    if self.probe is not None and self.probe.pid == kpid:
                        # Task 12: the background probe is killed.  It
                        # dies with the signal's status and it never
                        # answers again.
                        self.probe.exited = True
                        self.probe.exit_status = 137
                        self._probe_died(self.probe)
                        # A key that was held when the process died is
                        # still held: the fault that models it starts
                        # here.
                        self._key_stuck = True
                        self._stuck_mods = (self._tty_mods
                                           if self.probe_fault_key_not_released
                                           else 0)
                self._text += f"printf '__EXIT_%s_%d__\\n' {nonce} 0\n__EXIT_{nonce}_0__\n# "

            else:
                # Default generic command
                rc = getattr(self, "_last_rc", 0)
                self._last_rc = 0
                self._text += f"printf '__EXIT_%s_%d__\\n' {nonce} {rc}\n__EXIT_{nonce}_{rc}__\n# "
            return

        # 3. Direct stdin characters like 'q' or 'q\n'
        if "q" in cmd_str:
            if self.qmp:
                self.qmp.current_surface = self._terminal_surface()
            if not self.wait_quit_hang:
                self._last_rc = self.wait_quit_rc
                self._text += "\n# "

    def wait_for(self, predicate: Callable[[str], bool]) -> str:
        candidate = self._text[self._cursor:]
        if predicate(candidate):
            old = self._cursor
            self._cursor = len(self._text)
            return self._text[old:self._cursor]
        self._timed_out = True
        return ""

    # ── Task 11: the probe simulation ────────────────────────────

    def _start_probe(self, nonce: str, scenario: str = "interaction") -> None:
        self.probe = FakeProbe(self, nonce, scenario=scenario)
        self.probe.fault_stale_nonce = self.probe_fault_stale_nonce
        self.probe.fault_drop_key_up = self.probe_fault_drop_key_up
        self.probe.fault_caps_reflip = self.probe_fault_caps_reflip
        self.probe.fault_right_is_left = self.probe_fault_right_is_left
        self.probe.fault_sticky_modifier = self.probe_fault_sticky_modifier
        self.probe.fault_sigint = self.probe_fault_sigint
        self.probe.fault_pid_change = self.probe_fault_pid_change
        self.probe.fault_seq_gap = self.probe_fault_seq_gap
        self.probe.fault_no_ready = self.probe_fault_no_ready
        self.probe.fault_silent = self.probe_fault_silent
        self.probe.fault_no_ack = self.probe_fault_no_ack
        self.probe.fault_wrong_physical_key = self.probe_fault_wrong_physical_key
        self.probe.fault_textarea_extra = self.probe_fault_textarea_extra
        self.probe.fault_wheel_leak = self.probe_fault_wheel_leak
        self.probe.fault_no_multiline = self.probe_fault_no_multiline
        self.probe.fault_caps_no_flip = self.probe_fault_caps_no_flip
        self.probe.fault_wheel_wrong_step = self.probe_fault_wheel_wrong_step
        self.probe.fault_pointer_wrong = self.probe_fault_pointer_wrong
        self.probe.fault_fatal_no_assert_report = \
            self.probe_fault_fatal_no_assert_report
        self.probe.fault_stale_modifier = self.probe_fault_stale_modifier
        self.probe.fault_control_char = self.probe_fault_control_char
        self.probe.fault_deferred_newline = self.probe_fault_deferred_newline
        # Task 12: the new fault switches.
        self.probe.fault_owner_no_release = self.probe_fault_owner_no_release
        self.probe.fault_owner_wrong_ctl_seq = self.probe_fault_owner_wrong_ctl_seq
        self.probe.fault_owner_no_loss = self.probe_fault_owner_no_loss
        self.probe.fault_overflow_never = self.probe_fault_overflow_never
        self.probe.fault_overflow_dropped = self.probe_fault_overflow_dropped
        self.probe.fault_overflow_wrong_errno = self.probe_fault_overflow_wrong_errno
        self.probe.fault_no_lease = self.probe_fault_no_lease
        self.probe.fault_fatal_zero = self.probe_fault_fatal_zero
        self.probe.fault_key_not_released = self.probe_fault_key_not_released
        # Only the events injected after the probe started belong to this
        # run: the fake QMP object is shared between the SMP runs.
        self._probe_events_consumed = (
            len(self.qmp.input_events_sent) if self.qmp is not None else 0
        )
        if self.qmp is not None:
            # The probe takes the screen: the LVGL theme's surface.
            self.qmp.current_surface = FakeSurface(
                1024, 768, SURFACE_LVGL_GUI[1])
        self.probe.start()

    def _terminal_surface(self) -> "FakeSurface":
        """The surface the restore shows: the console.

        The fault makes it a solid RED screen.  A different solid colour
        is NOT the terminal, so the recovery check must reject it — the
        old rule (only the fault's colour family) would have accepted it.
        """
        if self.probe_fault_terminal_red:
            return FakeSurface(1024, 768, b"\xff\x00\x00" * (1024 * 768))
        return FakeSurface(1024, 768, b"\x00\x00\x00" * (1024 * 768))

    def _probe_died(self, probe: "FakeProbe") -> None:
        """The probe died: the screen goes back to the terminal."""
        self.probe_exit_status = probe.exit_status
        if self.probe_fault_leak_after_lease and self._shadow_last:
            # The command that was typed during the lease reached the
            # shell AFTER the lease ended: the post-lease check must see
            # the file.
            self._run_tty_line(self._shadow_last)
            self._shadow_last = ""
        if self.probe_fault_owner_close_releases and \
                self.active_hold_pid is not None:
            # The old probe's close releases the NEW owner's view: the
            # second hold dies with it.
            self.active_hold_pid = None
            if self.qmp is not None:
                self.qmp.current_surface = self._terminal_surface()
            return
        if self.active_hold_pid is not None:
            # The old probe's close must NOT release the new owner's view:
            # the screen still belongs to the new owner.
            return
        if self.qmp is not None:
            self.qmp.current_surface = self._terminal_surface()

    def _owner_probe_holds(self) -> bool:
        """Does the background owner probe hold the display?"""
        return (self.probe is not None
                and self.probe.scenario == "owner")

    def _screen_stays_gui(self) -> bool:
        """The fault: the display stays on the GUI's fault colour.

        The killed hold client does not give the display back, so the
        screen keeps the fault tool's solid colour and the terminal does
        not come back.  It is scoped to the OWNER scenario: the GUI-1
        cases have their own restore checks and must not be disturbed.
        """
        if not self.probe_fault_owner_screen_stays_gui:
            return False
        return (self.probe is not None
                and self.probe.scenario == "owner")

    def _run_test(self, body: str) -> int:
        """The `test` builtin: the files and the processes."""
        parts = body.split()
        negate = len(parts) > 1 and parts[1] == "!"
        args = parts[2:] if negate else parts[1:]
        result = False
        if len(args) >= 2 and args[0] == "-e":
            result = args[1] in self._files
        elif len(args) >= 2 and args[0] == "-d":
            match = re.search(r"/proc/(\d+)", args[1])
            if match:
                pid = int(match.group(1))
                result = pid == self.active_hold_pid
                if not result and self.probe is not None:
                    result = (pid == self.probe.pid and not self.probe.exited)
        if negate:
            result = not result
        return 0 if result else 1

    def _status_block(self, pid: int) -> str:
        """A /proc/<pid>/status block."""
        if pid == self.shell_pid:
            ppid = "" if self.probe_fault_no_ppid else f"PPid:\t{self.terminal_pid}\n"
            return (
                "Name:\tash\n"
                f"Pid:\t{self.shell_pid}\n"
                f"{ppid}"
                "State:\tS\n"
                "BirthId:\t3\n"
            )
        birth = "99" if self.terminal_restarted else self.terminal_birth
        return (
            "Name:\tterminal\n"
            f"Pid:\t{self.terminal_pid}\n"
            "PPid:\t1\n"
            "State:\tS\n"
            f"BirthId:\t{birth}\n"
        )

    def _advance_probe(self) -> None:
        """Consume the injected QMP input events and advance the probe."""
        if self.probe is None:
            return
        if self.qmp is None:
            return
        # One serial read: the probe's read counter advances before the
        # events of this read are processed.
        self.probe.begin_observe()
        events = self.qmp.input_events_sent[self._probe_events_consumed:]
        self._probe_events_consumed = len(self.qmp.input_events_sent)
        for event in events:
            if event.get("type") == "key":
                # The PHYSICAL modifier state belongs to the keyboard, not
                # to the lease: a key that is held across the end of a
                # lease is still held afterwards.  The session tracks it,
                # so the console TTY sees the same modifier state the
                # guest's keyboard has.
                self._track_modifier(event)
            if self.probe.exited or self._no_lease():
                # The lease is gone (or was never taken): the keyboard
                # belongs to the console TTY again.
                self._tty_event(event)
                continue
            # The lease owns the keyboard: the TTY does NOT see the
            # characters.  The fake still SHADOWS the line, so a fault can
            # replay it after the lease ended (the "the command reached
            # the shell too late" case).
            self._shadow_event(event)
            self.probe.handle(event)
            # The guest emits a STATE per state change, so every key edge
            # produces its own record (the runner waits for it).
            self.probe.emit_state_if_changed()
        if not self.probe.exited:
            self.probe.maybe_repeat()
            self.probe.emit_state_if_changed()

    def _shadow_event(self, event: dict) -> None:
        """Mirror the console TTY's line while the lease owns the keyboard.

        The characters are NOT executed (the lease owns the keyboard), but
        the last completed line is kept: a fault can replay it when the
        lease ends, which is the "the command typed during the lease
        reached the shell after the lease ended" case.
        """
        data = event.get("data") or {}
        qcode = (data.get("key") or {}).get("data")
        down = bool(data.get("down"))
        if qcode is None or qcode in MODIFIER_BITS or not down:
            return
        if qcode == "ret":
            self._shadow_last = self._shadow_line
            self._shadow_line = ""
            return
        if self._tty_mods & (MOD_LCTRL | MOD_RCTRL):
            return
        ch = self._tty_char(qcode)
        if ch:
            self._shadow_line += ch

    def _no_lease(self) -> bool:
        """Does the guest NOT hold the input?

        The fault is scoped to the CRASH probes: they exist to be killed
        while they hold the lease, so it is there that a guest that does
        not hold its input can be told apart from a guest that does.
        """
        if not self.probe_fault_no_lease:
            return False
        return self.probe is not None and self.probe.scenario in ("crash",
                                                                  "fatal")

    def _track_modifier(self, event: dict) -> None:
        """The physical modifier state of the keyboard."""
        data = event.get("data") or {}
        qcode = (data.get("key") or {}).get("data")
        if qcode not in MODIFIER_BITS:
            return
        bit = MODIFIER_BITS[qcode]
        if data.get("down"):
            self._tty_mods |= bit
        elif bit & self._stuck_mods:
            # The modifier that was HELD when the process died is never
            # released: it stays held, and the letters that follow come
            # out upper case.
            self._tty_mods |= bit
        else:
            self._tty_mods &= ~bit

    # ── the console TTY (the PS/2 keyboard path) ────────────────────
    #
    # The keyboard belongs to the console TTY when no lease holds it.
    # The characters are echoed by the TTY, and the Enter key runs the
    # line: the shell prints the output and a new prompt.

    def _tty_event(self, event: dict) -> None:
        """One input event on the NORMAL path."""
        kind = event.get("type")
        data = event.get("data") or {}
        if kind != "key":
            return
        down = bool(data.get("down"))
        qcode = (data.get("key") or {}).get("data")
        if qcode is None:
            return
        if self.probe_fault_no_ps2_recovery:
            # The keyboard never reaches the TTY again.
            return
        if qcode in MODIFIER_BITS:
            # The modifier state is tracked by the session (it belongs to
            # the keyboard, not to the lease).
            return
        if not down:
            return
        if qcode == "ret":
            self._text += "\n"
            self._run_tty_line(self._tty_line)
            self._tty_line = ""
            self._text += "# "
            return
        if self._tty_mods & (MOD_LCTRL | MOD_RCTRL):
            if qcode != "c":
                # Another Ctrl combination produces no character.
                return
            # The TTY's ISIG handling: the Ctrl-C clears the pending line
            # and the shell prints a new prompt.
            self._text += "^C\n# "
            self._tty_line = ""
            return
        ch = self._tty_char(qcode)
        if not ch:
            return
        self._tty_line += ch
        self._text += ch

    def _tty_char(self, qcode: str) -> str:
        base = FAKE_CHARS.get(qcode)
        if base is None:
            return ""
        shift = bool(self._tty_mods & (MOD_LSHIFT | MOD_RSHIFT))
        if base.isalpha():
            return base.upper() if shift else base
        return FAKE_SHIFTED.get(qcode, base) if shift else base

    def _run_tty_line(self, line: str) -> None:
        """Run one line that was typed through the PS/2 keyboard."""
        parts = line.split()
        if not parts:
            return
        cmd = parts[0]
        if cmd == "echo":
            args = parts[1:]
            redirect = None
            if ">" in args:
                index = args.index(">")
                redirect = args[index + 1] if index + 1 < len(args) else None
                args = args[:index]
            if redirect:
                # The output goes into the file, not into the terminal:
                # the file exists afterwards.
                self._files.add(redirect)
                return
            self._text += " ".join(args) + "\n"
            return
        if cmd == "printf":
            # The recovery canary: printf 'RECOVER_%s\n' <nonce>.
            # The OUTPUT is the evidence, and it is a line of its own:
            # the command's echo carries the format string and the nonce
            # separately, so the output cannot be a substring of it.
            match = re.match(r"^printf\s+'([^']*)'\s*(.*)$", line.strip())
            if match is None:
                return
            fmt = match.group(1)
            args = match.group(2).split()
            if self.probe_fault_canary_echo_only and fmt.startswith("RECOVER_"):
                # The command is echoed, but it never runs: there is no
                # output line of its own.
                return
            self._text += fake_printf(fmt, args)
            return
        if cmd in ("wait", "test", "rm"):
            return

    def observe(self, seconds: float) -> str:
        if self._panic_on_observe:
            self._text += "\nKERNEL PANIC: fatal exception in interrupt\n"
        if time.monotonic() >= self._deadline:
            # The budget is spent: the real session kills the child here.
            raise subprocess.TimeoutExpired(
                " ".join(self.argv), float(self._timeout_s))
        if (self.hang_after_probe and self.probe is not None
                and self.probe.started):
            # The guest stopped answering: only the budget can end the run.
            return ""
        self._advance_probe()
        old = self._cursor
        self._cursor = len(self._text)
        return self._text[old:self._cursor]

    def close(self) -> None:
        pass


class GuiRunnerUnitTests(unittest.TestCase):
    """Host-side unit tests for GUI runner logic."""

    def setUp(self):
        try:
            import qemutests.gui_test as gt
        except ImportError as e:
            self.fail(f"qemutests.gui_test failed to import: {e}")
        self.gt = gt
        self.tmp_dir = tempfile.TemporaryDirectory()
        self.build_dir = Path(self.tmp_dir.name)

        # Mock image and firmware files
        self.image = self.build_dir / "disk.img"
        self.firmware = self.build_dir / "OVMF.fd"
        self.image.write_bytes(b"FAKE_IMG" * 100)
        self.firmware.write_bytes(b"FAKE_FW" * 100)

    def tearDown(self):
        self.tmp_dir.cleanup()

    def _make_session_factory(self, **session_kwargs):
        qmp = FakeQMP()

        def factory(argv, run_dir, timeout_s, writable_stdin=True):
            sess = FakeProcessSession(argv, run_dir, timeout_s, writable_stdin, **session_kwargs)
            sess.qmp = qmp
            return sess

        return factory, qmp

    def test_import_has_no_side_effects(self):
        """Importing gui_test does not start QEMU or write files."""
        self.assertTrue(callable(getattr(self.gt, "test_gui", None)))
        self.assertTrue(callable(getattr(self.gt, "run_matrix", None)))

    def test_full_matrix_pass(self):
        """SMP=1 and SMP=2 both succeed with all 7 scenarios."""
        factory, qmp = self._make_session_factory()
        ok, reasons = self.gt.run_matrix(
            image=self.image,
            firmware=self.firmware,
            build_dir=self.build_dir,
            cpus=(1, 2),
            session_factory=factory,
            qmp_factory=lambda sock: qmp,
        )
        self.assertTrue(ok, f"Expected full matrix PASS, got reasons: {reasons}")
        self.assertEqual(len(reasons.get(1, [])), 0)
        self.assertEqual(len(reasons.get(2, [])), 0)

        # Verify result.json exists and has outcomes
        result_files = list(self.build_dir.glob("logs/tests/gui/*/result.json"))
        self.assertTrue(len(result_files) > 0, "result.json must be created")

    def test_boot_handshake_timeout(self):
        """Boot hang results in failure."""
        factory, qmp = self._make_session_factory(boot_hang=True)
        ok, reasons = self.gt.run_matrix(
            image=self.image,
            firmware=self.firmware,
            build_dir=self.build_dir,
            cpus=(1,),
            session_factory=factory,
            qmp_factory=lambda sock: qmp,
            timeout=0.2,
        )
        self.assertFalse(ok)
        self.assertTrue(any("boot" in r.lower() or "shell" in r.lower() or "timeout" in r.lower() for r in reasons[1]))

    def test_the_runner_rejects_each_bad_outcome(self) -> None:
        """Every bad runner outcome must fail the matrix.

        One subTest per outcome:

        * Canary command echoed back without independent output line
          fails.
        * Smoke test timeout fails.
        * Normal exit returning non-zero fails.
        * If test_lvgl does not get EBUSY when hold is active, test
          fails.
        * Fatal owner exit code other than 1 fails.
        * Fatal owner missing acquired marker fails.
        """
        cases = [
            ("canary-echo-only", "canary_echo_only", True, 0.2,
             ("canary", "handshake")),
            ("smoke-timeout", "smoke_timeout", True, 0.2,
             ("smoke", "timeout")),
            ("normal-exit-nonzero", "normal_exit_rc", 1, None,
             ("normal_exit", "exit")),
            ("busy-owner-not-busy", "busy_no_ebusy", True, None,
             ("busy", "ebusy")),
            ("fatal-owner-wrong-exit-code", "fatal_rc", 2, None,
             ("fatal", "exit")),
            ("fatal-owner-missing-acquired", "fatal_no_acquire", True, None,
             ("fatal", "acquired")),
        ]
        for name, attr, value, timeout, needles in cases:
            with self.subTest(case=name):
                factory, qmp = self._make_session_factory()

                def session_factory(argv, run_dir, timeout_s,
                                   writable_stdin=True):
                    sess = FakeProcessSession(argv, run_dir, timeout_s,
                                              writable_stdin)
                    setattr(sess, attr, value)
                    sess.qmp = qmp
                    return sess

                extra = {} if timeout is None else {"timeout": timeout}
                ok, reasons = self.gt.run_matrix(
                    image=self.image,
                    firmware=self.firmware,
                    build_dir=self.build_dir,
                    cpus=(1,),
                    session_factory=session_factory,
                    qmp_factory=lambda sock: qmp,
                    **extra,
                )
                self.assertFalse(ok)
                self.assertTrue(any(
                    any(needle in r.lower() for needle in needles)
                    for r in reasons[1]))

    def test_smoke_failure(self):
        """Smoke test non-zero exit or assertion failure fails."""
        factory, qmp = self._make_session_factory()

        def smoke_fail_factory(argv, run_dir, timeout_s, writable_stdin=True):
            sess = FakeProcessSession(argv, run_dir, timeout_s, writable_stdin)
            sess.smoke_fail = True
            sess.qmp = qmp
            return sess

        ok, reasons = self.gt.run_matrix(
            image=self.image,
            firmware=self.firmware,
            build_dir=self.build_dir,
            cpus=(1,),
            session_factory=smoke_fail_factory,
            qmp_factory=lambda sock: qmp,
        )
        self.assertFalse(ok)
        self.assertTrue(any("smoke" in r.lower() for r in reasons[1]))

    def test_qmp_screendump_error(self):
        """QMP screendump exception fails the run."""
        factory, qmp = self._make_session_factory()
        qmp.fail_screendump = True
        ok, reasons = self.gt.run_matrix(
            image=self.image,
            firmware=self.firmware,
            build_dir=self.build_dir,
            cpus=(1,),
            session_factory=factory,
            qmp_factory=lambda sock: qmp,
        )
        self.assertFalse(ok)
        self.assertTrue(any("qmp" in r.lower() for r in reasons[1]))

    def test_panic_in_observation_window(self):
        """Kernel panic in 1s observation window fails the run."""
        factory, qmp = self._make_session_factory(panic_on_observe=True)
        ok, reasons = self.gt.run_matrix(
            image=self.image,
            firmware=self.firmware,
            build_dir=self.build_dir,
            cpus=(1,),
            session_factory=factory,
            qmp_factory=lambda sock: qmp,
        )
        self.assertFalse(ok)
        self.assertTrue(any("panic" in r.lower() for r in reasons[1]))

    def test_wait_quit_failure(self):
        """Wait quit non-zero exit fails."""
        factory, qmp = self._make_session_factory()

        def wait_fail_factory(argv, run_dir, timeout_s, writable_stdin=True):
            sess = FakeProcessSession(argv, run_dir, timeout_s, writable_stdin)
            sess.wait_quit_rc = 1
            sess.qmp = qmp
            return sess

        ok, reasons = self.gt.run_matrix(
            image=self.image,
            firmware=self.firmware,
            build_dir=self.build_dir,
            cpus=(1,),
            session_factory=wait_fail_factory,
            qmp_factory=lambda sock: qmp,
        )
        self.assertFalse(ok)
        self.assertTrue(any("wait" in r.lower() for r in reasons[1]))

    def test_surface_helpers(self):
        """Pure helper tests for PPM parser and surface predicates."""
        ppm_data = b"P6\n2 2\n255\n\xff\x00\xaa\xff\x00\xaa\xff\x00\xaa\xff\x00\xaa"
        surf = self.gt.parse_ppm(ppm_data)
        self.assertEqual(surf.width, 2)
        self.assertEqual(surf.height, 2)
        self.assertTrue(self.gt.is_fault_pure_color(surf))

        black_data = b"P6\n2 2\n255\n\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00"
        black_surf = self.gt.parse_ppm(black_data)
        self.assertFalse(self.gt.is_fault_pure_color(black_surf))
        self.assertEqual(self.gt.surface_diff(surf, black_surf), 1.0)
        self.assertEqual(self.gt.surface_diff(surf, surf), 0.0)

    def test_main_exit_codes(self):
        """CLI main() returns 2 on missing firmware and 1 on test failure."""
        rc = self.gt.main(["--firmware", ""])
        self.assertEqual(rc, 2)



if __name__ == "__main__":
    unittest.main()
