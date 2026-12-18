#!/usr/bin/env python3
"""OS01 GUI-6 窗口化终端 (user/terminal --windowed) QEMU 端到端门禁。

覆盖规格 §8.2 与实施计划 Commit 5 的 6 个真机端到端验证阶段（SMP=1 与 SMP=2）：
1. 启动 /bin/wm 与两个独立窗口化终端 (TermA, TermB)，验证多实例 ptsname_r 互异、双缓冲渲染与非纯色帧。
2. 拖拽 TermB 至右侧形成并排无遮挡布局，验证焦点隔离与键盘仅路由至聚焦窗口。
3. 在 TermA 中运行 sleep 30 并通过 QMP 发送 Ctrl-C，验证 SIGINT 仅中断前台任务且 ash 存活。
4. 在 TermA 中运行 alt-screen 脚本 (\033[?1049h / \033[?1049l)，验证 alt_active 状态与帧缓冲像素切换。
5. 在 TermA 中运行 --winch-probe 并拖拽右下角缩放手柄 (+96, +64)，验证 TIOCSWINSZ + SIGWINCH 同步更新。
6. 点击 TermB 的 SSD 关闭按钮，验证 TermB 与其子 shell 退出、窗口回收，同时 TermA 存活且可继续执行命令，最后优雅停机无 panic。
"""

from __future__ import annotations

import argparse
import os
import re
import signal
import sys
import tempfile
import time
import uuid
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Callable, Dict, List, Optional, Tuple

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from qemutests.gui_input_test import qmp_btn_event, qmp_key_event, qmp_rel_event  # noqa: E402
from qemutests.harness.proto_v2 import TestChanReader  # noqa: E402
from qemutests.gui_test import (  # noqa: E402
    QmpClient,
    Surface,
    _panic_in,
    _qemu_argv,
    _sha256,
    is_fault_pure_color,
    surface_diff,
)

CORE_MATRIX = (1, 2)
KEY_PACE_SECONDS = 0.045
MOUSE_PACE_SECONDS = 0.03
MOUSE_STEP_MAX = 48
STARTUP_TIMEOUT_SECONDS = 25.0
MIN_DISTINCT_COLORS = 4
MIN_SURFACE_DIFF = 0.01

_ACTIVE_RUNNERS: List["TerminalWmCaseRunner"] = []

_CHAR_TO_QCODE: Dict[str, str] = {
    " ": "spc",
    "-": "minus",
    ".": "dot",
    "/": "slash",
}


def _distinct_colors(surface: Surface, step: int = 4) -> int:
    colors = set()
    for y in range(0, surface.height, step):
        for x in range(0, surface.width, step):
            colors.add(surface.pixel(x, y))
    return len(colors)


def _parse_kv_file(text: str) -> Dict[str, str]:
    out: Dict[str, str] = {}
    for line in text.splitlines():
        line = line.strip()
        if "=" in line:
            k, v = line.split("=", 1)
            out[k.strip()] = v.strip()
    return out


def _parse_win_entry(val: str) -> Dict[str, Any]:
    d: Dict[str, Any] = {}
    for part in val.split(","):
        if ":" in part:
            k, v = part.split(":", 1)
            if k in ("id", "mapped", "fx", "fy", "fw", "fh", "cx", "cy", "cw", "ch"):
                try:
                    d[k] = int(v)
                except ValueError:
                    d[k] = 0
            else:
                d[k] = v
    return d


def _rect_contains(r: Dict[str, Any], x: int, y: int) -> bool:
    return r["fx"] <= x < r["fx"] + r["fw"] and r["fy"] <= y < r["fy"] + r["fh"]


class TerminalWmCaseRunner:
    def __init__(
        self,
        smp: int,
        image: Path,
        firmware: Path,
        log: Callable[[str], None] = print,
        session_factory: Optional[Callable] = None,
        qmp_factory: Optional[Callable] = None,
        run_dir: Optional[Path] = None,
        timeout: Optional[float] = None,
    ):
        self.smp = smp
        self.image = image
        self.firmware = firmware
        self.log = log
        self.session_factory = session_factory
        self.qmp_factory = qmp_factory
        self.run_dir = run_dir or Path(tempfile.mkdtemp(prefix=f"os01-term-wm-smp{smp}-"))
        self.timeout = timeout if timeout is not None else 240.0
        self.boot_timeout = min(self.timeout, 35.0)
        self.cmd_timeout = min(self.timeout, 15.0)
        self.qmp: Optional[Any] = None
        self.session: Optional[Any] = None

    def _wait_shell(self) -> bool:
        deadline = time.monotonic() + self.boot_timeout
        while time.monotonic() < deadline:
            text = self.session.text
            if text.endswith("# ") or "\n# " in text:
                return True
            try:
                self.session.observe(0.1)
            except Exception:
                pass
        return False

    def _send_canary(self, timeout: float = 5.0) -> bool:
        nonce = f"CANARY_{self.smp}_{time.time_ns()}"
        cmd = f"printf '__SHELL_%s__\\n' {nonce}\n".encode()
        offset_before = len(self.session.text)
        self.session.send(cmd)
        pat = re.compile(rf"(^|\n)__SHELL_{re.escape(nonce)}__(\r?\n|$)")
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if pat.search(self.session.text[offset_before:]):
                return True
            try:
                self.session.observe(0.1)
            except Exception:
                pass
        return False

    def _run_cmd_with_rc(self, cmd: str, timeout: float = 10.0) -> Tuple[bool, int, str]:
        nonce = f"CMD_{self.smp}_{time.time_ns()}"
        full_cmd = f"{cmd}\nprintf '__EXIT_%s_%d__\\n' {nonce} $?\n".encode()
        offset_before = len(self.session.text)
        self.session.send(full_cmd)
        pat = re.compile(rf"(^|\n)__EXIT_{re.escape(nonce)}_(-?\d+)__(\r?\n|$)")
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            m = pat.search(self.session.text[offset_before:])
            if m:
                return True, int(m.group(2)), self.session.text[offset_before:]
            try:
                self.session.observe(0.1)
            except Exception:
                pass
        return False, -1, self.session.text[offset_before:]

    def _read_text_file(self, guest_path: str, timeout: float = 3.0) -> Optional[str]:
        nonce = f"TF_{self.smp}_{time.time_ns()}"
        cmd = (
            f"if [ -f {guest_path} ]; then "
            f"printf '__TF_B_%s__\\n' {nonce}; cat {guest_path}; printf '\\n__TF_E_%s__\\n' {nonce}; "
            f"else printf '__TF_MISS_%s__\\n' {nonce}; fi\n"
        ).encode()
        offset_before = len(self.session.text)
        self.session.send(cmd)
        pat_ok = re.compile(
            rf"__TF_B_{re.escape(nonce)}__\r?\n(.*?)\r?\n__TF_E_{re.escape(nonce)}__",
            re.DOTALL,
        )
        pat_miss = re.compile(rf"__TF_MISS_{re.escape(nonce)}__")
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            chunk = self.session.text[offset_before:]
            m = pat_ok.search(chunk)
            if m:
                return m.group(1)
            if pat_miss.search(chunk):
                return None
            try:
                self.session.observe(0.05)
            except Exception:
                pass
        return None

    def _wait_file_contains(self, guest_path: str, needle: str, timeout: float = 12.0) -> Optional[str]:
        deadline = time.monotonic() + timeout
        last: Optional[str] = None
        while time.monotonic() < deadline:
            txt = self._read_text_file(guest_path, timeout=min(2.0, timeout))
            if txt is not None:
                last = txt
                if needle in txt:
                    return txt
            time.sleep(0.12)
        return last

    def _read_kv_file(self, guest_path: str, timeout: float = 3.0) -> Optional[Dict[str, str]]:
        txt = self._read_text_file(guest_path, timeout=timeout)
        if txt is None:
            return None
        return _parse_kv_file(txt)

    def _wait_kv(
        self,
        guest_path: str,
        predicate: Callable[[Dict[str, str]], bool],
        timeout: float = 12.0,
    ) -> Optional[Dict[str, str]]:
        deadline = time.monotonic() + timeout
        last: Optional[Dict[str, str]] = None
        while time.monotonic() < deadline:
            kv = self._read_kv_file(guest_path, timeout=min(2.0, timeout))
            if kv is not None:
                last = kv
                if predicate(kv):
                    return kv
            time.sleep(0.12)
        return last

    def _get_wm_windows(self, wm_kv: Dict[str, str]) -> List[Dict[str, Any]]:
        count = int(wm_kv.get("windows", "0"))
        wins: List[Dict[str, Any]] = []
        for i in range(count):
            raw = wm_kv.get(f"win_{i}")
            if raw:
                wins.append(_parse_win_entry(raw))
        return wins

    def _find_window(self, wm_kv: Dict[str, str], title: str) -> Optional[Dict[str, Any]]:
        for w in self._get_wm_windows(wm_kv):
            if w.get("title") == title:
                return w
        return None

    def _screendump(self, label: str, reasons: Optional[List[str]] = None) -> Optional[Surface]:
        shot_path = self.run_dir / f"{label}.ppm"
        try:
            return self.qmp.screendump(shot_path)
        except Exception as exc:
            if reasons is not None:
                reasons.append(f"QMP screendump failed at {label}: {exc}")
            return None

    def _wait_for_surface_change(
        self, baseline: Surface, label: str, timeout: float = 8.0
    ) -> Optional[Surface]:
        """Poll screendumps until the framebuffer differs visibly from baseline.

        The app probe file (for example alt_active=1) is updated as soon as the
        terminal parses the escape sequence, but the WM compositor may still
        need several frames before the new content reaches the framebuffer.
        Under heavily loaded CI QEMU (TCG) that can exceed a fixed sleep, so
        wait for actual pixels instead. Pump the serial log each round so guest
        output is never left unread.
        """
        deadline = time.monotonic() + timeout
        latest: Optional[Surface] = None
        while time.monotonic() < deadline:
            shot = self._screendump(label)
            if shot is not None:
                latest = shot
                if surface_diff(baseline, shot) >= 0.002:
                    return shot
            try:
                self.session.observe(0.1)
            except Exception:
                pass
            time.sleep(0.15)
        return latest

    def _observe_check_panic(self, label: str, reasons: List[str]) -> bool:
        try:
            self.session.observe(0.2)
        except Exception:
            pass
        if _panic_in(self.session.text):
            reasons.append(f"[{label}] kernel panic detected in serial log")
            return False
        return True

    def _tap_key(self, qcode: str) -> None:
        self.qmp.input_events([qmp_key_event(True, qcode)])
        time.sleep(KEY_PACE_SECONDS)
        self.qmp.input_events([qmp_key_event(False, qcode)])
        time.sleep(KEY_PACE_SECONDS)

    def _type_ascii_line(self, text: str) -> None:
        """通过 QMP 逐键发送纯小写/数字/空格/斜杠/点/连字符命令并回车（无需 Shift）。"""
        for ch in text:
            if "a" <= ch <= "z" or "0" <= ch <= "9":
                qcode = ch
            elif ch in _CHAR_TO_QCODE:
                qcode = _CHAR_TO_QCODE[ch]
            else:
                raise ValueError(f"unsupported unshifted character in QMP typing: {ch!r}")
            self._tap_key(qcode)
        self._tap_key("ret")

    def _send_ctrl_c(self) -> None:
        self.qmp.input_events([qmp_key_event(True, "ctrl")])
        time.sleep(KEY_PACE_SECONDS)
        self.qmp.input_events([qmp_key_event(True, "c")])
        time.sleep(KEY_PACE_SECONDS)
        self.qmp.input_events([qmp_key_event(False, "c")])
        time.sleep(KEY_PACE_SECONDS)
        self.qmp.input_events([qmp_key_event(False, "ctrl")])
        time.sleep(KEY_PACE_SECONDS)

    def _move_rel(self, dx: int, dy: int) -> None:
        while dx != 0 or dy != 0:
            sx = max(-MOUSE_STEP_MAX, min(MOUSE_STEP_MAX, dx))
            sy = max(-MOUSE_STEP_MAX, min(MOUSE_STEP_MAX, dy))
            evs = []
            if sx != 0:
                evs.append(qmp_rel_event("x", sx))
            if sy != 0:
                evs.append(qmp_rel_event("y", sy))
            if evs:
                self.qmp.input_events(evs)
            dx -= sx
            dy -= sy
            time.sleep(MOUSE_PACE_SECONDS)

    def _move_pointer_to(self, wm_probe_path: str, target_x: int, target_y: int) -> Optional[Dict[str, str]]:
        kv = self._read_kv_file(wm_probe_path, timeout=2.0)
        for _ in range(5):
            if kv is None:
                kv = self._read_kv_file(wm_probe_path, timeout=2.0)
                if kv is None:
                    return None
            cur_x = int(kv.get("ptr_x", "0"))
            cur_y = int(kv.get("ptr_y", "0"))
            dx = target_x - cur_x
            dy = target_y - cur_y
            if abs(dx) <= 2 and abs(dy) <= 2:
                return kv
            self._move_rel(dx, dy)
            time.sleep(0.12)
            kv = self._read_kv_file(wm_probe_path, timeout=2.0)
        return kv

    def _click_at(self, wm_probe_path: str, x: int, y: int) -> None:
        self._move_pointer_to(wm_probe_path, x, y)
        self.qmp.input_events([qmp_btn_event(True, "left")])
        time.sleep(0.08)
        self.qmp.input_events([qmp_btn_event(False, "left")])
        time.sleep(0.08)

    def _serial_tail(self, limit: int = 1200) -> str:
        try:
            text = self.session.text
            return (" | serial tail: " + text[-limit:].replace("\n", "\\n")) if text else ""
        except Exception:
            return ""

    def _fail(
        self,
        reasons: List[str],
        outcomes: List[dict],
        case_name: str,
        message: str,
    ) -> Tuple[bool, List[str], List[dict]]:
        reason = f"[{case_name}] {message}{self._serial_tail()}"
        reasons.append(reason)
        outcomes.append({"smp": self.smp, "case": case_name, "status": "FAIL", "reason": reason})
        return False, reasons, outcomes

    def run_all(self) -> Tuple[bool, List[str], List[dict]]:
        reasons: List[str] = []
        outcomes: List[dict] = []
        self.run_dir.mkdir(parents=True, exist_ok=True)
        qmp_sock = f"/tmp/os01-term-wm-smp{self.smp}-{uuid.uuid4().hex[:8]}.sock"
        testchan_log = self.run_dir / "testchan.log"
        argv = _qemu_argv(str(self.image), str(self.firmware), qmp_sock, smp=self.smp)
        if not self.session_factory:
            argv.extend([
                "-chardev", f"file,id=os01test,path={testchan_log}",
                "-device", "isa-debugcon,iobase=0xe9,chardev=os01test",
                "-device", "pvpanic",
            ])

        try:
            if self.session_factory:
                self.session = self.session_factory(argv, self.run_dir, self.timeout, writable_stdin=True)
            else:
                from qemutests.harness.process import ProcessSession

                self.session = ProcessSession(
                    argv=argv,
                    run_dir=self.run_dir,
                    timeout_s=self.timeout,
                    writable_stdin=True,
                )
            self.session.start()
        except Exception as exc:
            reasons.append(f"QEMU launch failed: {exc}")
            self.close()
            return False, reasons, outcomes

        try:
            try:
                self.qmp = self.qmp_factory(qmp_sock) if self.qmp_factory else QmpClient(qmp_sock, timeout=15.0)
                self.qmp.connect()
            except Exception as exc:
                reasons.append(f"QMP connect failed: {exc}")
                return False, reasons, outcomes

            set_transcript = getattr(self.qmp, "set_transcript", None)
            if set_transcript is not None:
                try:
                    set_transcript(self.run_dir / "qmp-input-events.jsonl")
                except Exception as exc:
                    reasons.append(f"QMP transcript failed: {exc}")
                    return False, reasons, outcomes

            # ── 0. Boot, handshake & prepare Shift-free helper scripts ──
            case_name = "boot/handshake"
            self.log(f"  [terminal-wm smp={self.smp}] {case_name}")
            if not self._wait_shell() or not self._send_canary(timeout=self.cmd_timeout):
                return self._fail(reasons, outcomes, case_name, "boot/shell handshake failed")

            for scmd in (
                "echo 'echo FOCUSED_A > /tmp/ga.txt' > /tmp/sa.sh",
                "echo 'echo FOCUSED_B > /tmp/gb.txt' > /tmp/sb.sh",
                "echo 'echo ALIVE_OK > /tmp/alive.txt' > /tmp/salive.sh",
                "echo 'echo SURVIVED > /tmp/surv.txt' > /tmp/ssurv.sh",
                "echo 'printf \"\\033[?1049h\\033[2J\\033[H\"' > /tmp/salt.sh",
                "echo 'for i in 1 2 3 4 5 6 7 8; do' >> /tmp/salt.sh",
                "echo 'printf \"\\033[47;30mALT_LINE_XXXXXXXXXXXXXX\\033[0m\\n\"' >> /tmp/salt.sh",
                "echo 'done' >> /tmp/salt.sh",
                "echo 'echo ON > /tmp/alt_on; read d' >> /tmp/salt.sh",
                "echo 'printf \"\\033[?1049l\\n\"; echo OFF > /tmp/alt_off' >> /tmp/salt.sh",
            ):
                ok, rc, _ = self._run_cmd_with_rc(scmd, timeout=self.cmd_timeout)
                if not ok or rc != 0:
                    return self._fail(
                        reasons,
                        outcomes,
                        case_name,
                        f"failed to create helper script ({scmd}): ok={ok}, rc={rc}",
                    )

            baseline_shot = self._screendump("01_baseline", reasons)
            if baseline_shot is None:
                return self._fail(reasons, outcomes, case_name, "baseline screendump failed")
            outcomes.append({"smp": self.smp, "case": case_name, "status": "PASS"})

            # ── 1. Launch /bin/wm and two windowed terminals (TermA, TermB) ──
            case_name = "term_wm_dual_launch"
            self.log(f"  [terminal-wm smp={self.smp}] {case_name}")
            wm_nonce = f"twm{self.smp}_{int(time.time())}"
            wm_probe = f"/tmp/wm-probe-{wm_nonce}.state"
            ok, rc, _ = self._run_cmd_with_rc(
                f"/bin/wm --socket /tmp/wm.sock --probe {wm_nonce} & printf '%s\\n' \"$!\" > /tmp/wm.pid",
                timeout=self.cmd_timeout,
            )
            if not ok or rc != 0:
                return self._fail(reasons, outcomes, case_name, f"failed to launch /bin/wm (ok={ok}, rc={rc})")
            wm_kv = self._wait_kv(wm_probe, lambda d: d.get("ready") == "1", timeout=STARTUP_TIMEOUT_SECONDS)
            if not wm_kv or wm_kv.get("ready") != "1":
                return self._fail(reasons, outcomes, case_name, f"wm did not become ready: {wm_kv}")

            for cmd in (
                "/bin/terminal --windowed --socket /tmp/wm.sock --width 360 --height 240 "
                "--title TermA --probe /tmp/term_a.state & printf '%s\\n' \"$!\" > /tmp/term_a.pid",
                "/bin/terminal --windowed --socket /tmp/wm.sock --width 360 --height 240 "
                "--title TermB --probe /tmp/term_b.state & printf '%s\\n' \"$!\" > /tmp/term_b.pid",
            ):
                ok, rc, _ = self._run_cmd_with_rc(cmd, timeout=self.cmd_timeout)
                if not ok or rc != 0:
                    return self._fail(reasons, outcomes, case_name, f"failed to launch terminal: {cmd}")

            wm_kv = self._wait_kv(
                wm_probe,
                lambda d: int(d.get("windows", "0")) >= 2 and int(d.get("clients", "0")) >= 2,
                timeout=STARTUP_TIMEOUT_SECONDS,
            )
            if not wm_kv or int(wm_kv.get("windows", "0")) < 2:
                return self._fail(reasons, outcomes, case_name, f"expected 2 mapped terminal windows, got {wm_kv}")

            ta_kv = self._wait_kv("/tmp/term_a.state", lambda d: d.get("ready") == "1", timeout=15.0)
            tb_kv = self._wait_kv("/tmp/term_b.state", lambda d: d.get("ready") == "1", timeout=15.0)
            if not ta_kv or ta_kv.get("ready") != "1" or not tb_kv or tb_kv.get("ready") != "1":
                return self._fail(reasons, outcomes, case_name, f"terminal probes not ready: A={ta_kv} B={tb_kv}")

            pty_a = ta_kv.get("pty_path", "")
            pty_b = tb_kv.get("pty_path", "")
            if not pty_a.startswith("/dev/pts") or not pty_b.startswith("/dev/pts") or pty_a == pty_b:
                return self._fail(reasons, outcomes, case_name, f"expected distinct /dev/pts paths: A={pty_a} B={pty_b}")

            if int(ta_kv.get("shell_pid", "0")) <= 0 or int(tb_kv.get("shell_pid", "0")) <= 0:
                return self._fail(reasons, outcomes, case_name, f"invalid shell_pid: A={ta_kv} B={tb_kv}")

            # Wait briefly for ash prompts to render into both windows
            time.sleep(0.6)
            shot_dual = self._screendump("02_dual_terminals", reasons)
            if shot_dual is None or is_fault_pure_color(shot_dual):
                return self._fail(reasons, outcomes, case_name, "invalid screendump with 2 terminal windows")
            if _distinct_colors(shot_dual) < MIN_DISTINCT_COLORS:
                return self._fail(reasons, outcomes, case_name, "dual-terminal screendump lacks distinct colors")
            if surface_diff(baseline_shot, shot_dual) < MIN_SURFACE_DIFF:
                return self._fail(reasons, outcomes, case_name, "screen did not change after launching terminals")
            outcomes.append({"smp": self.smp, "case": case_name, "status": "PASS"})

            # ── 2. Drag TermB rightwards (+480, +20) & verify focus/keyboard isolation ──
            case_name = "term_wm_focus_and_input_isolation"
            self.log(f"  [terminal-wm smp={self.smp}] {case_name}")
            win_b = self._find_window(wm_kv, "TermB")
            win_a = self._find_window(wm_kv, "TermA")
            if not win_a or not win_b:
                return self._fail(reasons, outcomes, case_name, f"missing TermA/TermB in wm probe: {wm_kv}")

            orig_b_fx = win_b["fx"]
            # Drag TermB by titlebar (+480, +20) so it sits cleanly to the right of TermA
            self._move_pointer_to(wm_probe, win_b["fx"] + win_b["fw"] // 2, win_b["fy"] + 12)
            self.qmp.input_events([qmp_btn_event(True, "left")])
            time.sleep(0.08)
            self._move_rel(480, 20)
            time.sleep(0.08)
            self.qmp.input_events([qmp_btn_event(False, "left")])

            wm_kv = self._wait_kv(
                wm_probe,
                lambda d: (self._find_window(d, "TermB") or {}).get("fx", 0) >= orig_b_fx + 350,
                timeout=8.0,
            )
            win_b = self._find_window(wm_kv, "TermB") if wm_kv else None
            if not win_b or win_b["fx"] < orig_b_fx + 350:
                return self._fail(reasons, outcomes, case_name, f"TermB drag failed: {win_b}")

            # Ensure TermB is focused
            tb_kv = self._wait_kv("/tmp/term_b.state", lambda d: d.get("focused") == "1", timeout=6.0)
            if not tb_kv or tb_kv.get("focused") != "1":
                self._click_at(wm_probe, win_b["cx"] + 30, win_b["cy"] + 30)
                tb_kv = self._wait_kv("/tmp/term_b.state", lambda d: d.get("focused") == "1", timeout=6.0)
            if not tb_kv or tb_kv.get("focused") != "1":
                return self._fail(reasons, outcomes, case_name, f"TermB did not gain focus: {tb_kv}")

            self._type_ascii_line("sh /tmp/sb.sh")
            gb_txt = self._wait_file_contains("/tmp/gb.txt", "FOCUSED_B", timeout=12.0)
            if not gb_txt or "FOCUSED_B" not in gb_txt:
                return self._fail(reasons, outcomes, case_name, f"TermB did not execute sb.sh: {gb_txt!r}")

            ta_kv = self._read_kv_file("/tmp/term_a.state", timeout=3.0)
            if not ta_kv or int(ta_kv.get("key_events", "99")) != 0:
                return self._fail(reasons, outcomes, case_name, f"unfocused TermA leaked key events: {ta_kv}")

            # Click TermA to switch focus
            win_a = self._find_window(wm_kv, "TermA")
            if not win_a:
                return self._fail(reasons, outcomes, case_name, "TermA missing from wm probe")
            self._click_at(wm_probe, win_a["cx"] + 30, win_a["cy"] + 30)

            ta_kv = self._wait_kv("/tmp/term_a.state", lambda d: d.get("focused") == "1", timeout=6.0)
            tb_kv = self._wait_kv("/tmp/term_b.state", lambda d: d.get("focused") == "0", timeout=6.0)
            if not ta_kv or ta_kv.get("focused") != "1" or not tb_kv or tb_kv.get("focused") != "0":
                return self._fail(reasons, outcomes, case_name, f"focus switch to TermA failed: A={ta_kv} B={tb_kv}")

            prev_b_keys = int(tb_kv.get("key_events", "0"))
            self._type_ascii_line("sh /tmp/sa.sh")
            ga_txt = self._wait_file_contains("/tmp/ga.txt", "FOCUSED_A", timeout=12.0)
            if not ga_txt or "FOCUSED_A" not in ga_txt:
                return self._fail(reasons, outcomes, case_name, f"TermA did not execute sa.sh: {ga_txt!r}")

            tb_kv = self._read_kv_file("/tmp/term_b.state", timeout=3.0)
            if not tb_kv or int(tb_kv.get("key_events", "0")) != prev_b_keys:
                return self._fail(reasons, outcomes, case_name, f"unfocused TermB leaked key events: {tb_kv}")

            outcomes.append({"smp": self.smp, "case": case_name, "status": "PASS"})

            # ── 3. Ctrl-C interrupts foreground sleep while ash survives ──
            case_name = "term_wm_ctrl_c_sigint"
            self.log(f"  [terminal-wm smp={self.smp}] {case_name}")
            self._type_ascii_line("sleep 30")
            time.sleep(0.6)
            self._send_ctrl_c()
            time.sleep(0.3)
            self._type_ascii_line("sh /tmp/salive.sh")
            alive_txt = self._wait_file_contains("/tmp/alive.txt", "ALIVE_OK", timeout=10.0)
            if not alive_txt or "ALIVE_OK" not in alive_txt:
                return self._fail(reasons, outcomes, case_name, f"Ctrl-C failed or shell died: {alive_txt!r}")
            outcomes.append({"smp": self.smp, "case": case_name, "status": "PASS"})

            # ── 4. Alt-screen (\e[?1049h / \e[?1049l) rendering & restore ──
            case_name = "term_wm_alt_screen"
            self.log(f"  [terminal-wm smp={self.smp}] {case_name}")
            shot_pre_alt = self._screendump("03_pre_alt", reasons)
            if shot_pre_alt is None:
                return self._fail(reasons, outcomes, case_name, "screendump failed before alt_on")
            self._type_ascii_line("sh /tmp/salt.sh")
            alt_on_txt = self._wait_file_contains("/tmp/alt_on", "ON", timeout=12.0)
            if not alt_on_txt or "ON" not in alt_on_txt:
                return self._fail(reasons, outcomes, case_name, f"salt.sh did not reach alt_on: {alt_on_txt!r}")

            ta_kv = self._wait_kv("/tmp/term_a.state", lambda d: d.get("alt_active") == "1", timeout=6.0)
            if not ta_kv or ta_kv.get("alt_active") != "1":
                return self._fail(reasons, outcomes, case_name, f"TermA alt_active did not become 1: {ta_kv}")

            shot_alt_on = self._wait_for_surface_change(shot_pre_alt, "04_alt_on")
            if shot_alt_on is None:
                return self._fail(reasons, outcomes, case_name, "screendump failed at alt_on")
            if surface_diff(shot_pre_alt, shot_alt_on) < 0.002:
                return self._fail(reasons, outcomes, case_name, "alt-screen content did not become visible")

            self._tap_key("ret")
            alt_off_txt = self._wait_file_contains("/tmp/alt_off", "OFF", timeout=12.0)
            if not alt_off_txt or "OFF" not in alt_off_txt:
                return self._fail(reasons, outcomes, case_name, f"salt.sh did not exit alt-screen: {alt_off_txt!r}")

            ta_kv = self._wait_kv("/tmp/term_a.state", lambda d: d.get("alt_active") == "0", timeout=6.0)
            if not ta_kv or ta_kv.get("alt_active") != "0":
                return self._fail(reasons, outcomes, case_name, f"TermA alt_active did not return to 0: {ta_kv}")

            shot_alt_off = self._wait_for_surface_change(shot_alt_on, "05_alt_off")
            if shot_alt_off is None:
                return self._fail(reasons, outcomes, case_name, "screendump failed at alt_off")
            if surface_diff(shot_alt_on, shot_alt_off) < 0.002:
                return self._fail(reasons, outcomes, case_name, "alt-screen toggle produced no visible pixel change")
            outcomes.append({"smp": self.smp, "case": case_name, "status": "PASS"})

            # ── 5. Window resize drag -> TIOCSWINSZ + SIGWINCH ──
            case_name = "term_wm_resize_sigwinch"
            self.log(f"  [terminal-wm smp={self.smp}] {case_name}")
            self._type_ascii_line("/bin/terminal --winch-probe /tmp/winch.txt 20")
            winch_kv = self._wait_kv("/tmp/winch.txt", lambda d: d.get("ready") == "1", timeout=12.0)
            if not winch_kv or winch_kv.get("ready") != "1":
                return self._fail(reasons, outcomes, case_name, f"winch-probe did not become ready: {winch_kv}")

            wm_kv = self._read_kv_file(wm_probe, timeout=3.0)
            win_a = self._find_window(wm_kv, "TermA") if wm_kv else None
            ta_kv = self._read_kv_file("/tmp/term_a.state", timeout=3.0)
            if not win_a or not ta_kv:
                return self._fail(reasons, outcomes, case_name, f"missing TermA geometry before resize: {win_a} {ta_kv}")

            orig_w = int(ta_kv.get("width", "0"))
            orig_h = int(ta_kv.get("height", "0"))
            grip_x = win_a["fx"] + win_a["fw"] - 4
            grip_y = win_a["fy"] + win_a["fh"] - 4
            self._move_pointer_to(wm_probe, grip_x, grip_y)
            self.qmp.input_events([qmp_btn_event(True, "left")])
            time.sleep(0.08)
            self._move_rel(96, 64)
            time.sleep(0.08)
            self.qmp.input_events([qmp_btn_event(False, "left")])

            ta_kv = self._wait_kv(
                "/tmp/term_a.state",
                lambda d: int(d.get("resize_count", "0")) >= 1
                and int(d.get("width", "0")) > orig_w
                and int(d.get("height", "0")) > orig_h,
                timeout=10.0,
            )
            if not ta_kv or int(ta_kv.get("resize_count", "0")) < 1:
                return self._fail(reasons, outcomes, case_name, f"TermA did not record resize: {ta_kv}")

            new_w = int(ta_kv["width"])
            new_h = int(ta_kv["height"])
            new_rows = int(ta_kv["rows"])
            new_cols = int(ta_kv["cols"])

            winch_kv = self._wait_kv(
                "/tmp/winch.txt",
                lambda d: int(d.get("sigwinch_count", "0")) >= 1
                and int(d.get("ws_row", "0")) == new_rows
                and int(d.get("ws_col", "0")) == new_cols,
                timeout=10.0,
            )
            if (
                not winch_kv
                or int(winch_kv.get("sigwinch_count", "0")) < 1
                or int(winch_kv.get("ws_row", "0")) != new_rows
                or int(winch_kv.get("ws_col", "0")) != new_cols
                or int(winch_kv.get("ws_xpixel", "0")) != new_w
                or int(winch_kv.get("ws_ypixel", "0")) != new_h
            ):
                return self._fail(
                    reasons,
                    outcomes,
                    case_name,
                    f"SIGWINCH/winsize mismatch: probe={winch_kv} term_a=({new_rows}x{new_cols}, {new_w}x{new_h})",
                )

            # Stop --winch-probe so ash regains prompt
            self._send_ctrl_c()
            time.sleep(0.3)
            outcomes.append({"smp": self.smp, "case": case_name, "status": "PASS"})

            # ── 6. Click TermB SSD close button -> TermB & shell exit, TermA survives ──
            case_name = "term_wm_close_and_isolation"
            self.log(f"  [terminal-wm smp={self.smp}] {case_name}")
            tb_kv = self._read_kv_file("/tmp/term_b.state", timeout=3.0)
            wm_kv = self._read_kv_file(wm_probe, timeout=3.0)
            win_a = self._find_window(wm_kv, "TermA") if wm_kv else None
            win_b = self._find_window(wm_kv, "TermB") if wm_kv else None
            if not tb_kv or not win_a or not win_b:
                return self._fail(reasons, outcomes, case_name, f"missing TermB state before close: {tb_kv} {win_b}")

            tb_shell_pid = int(tb_kv.get("shell_pid", "0"))
            # Close button sits in [fx + fw - 25, fx + fw - 5) x [fy + 3, fy + 21)
            close_x = win_b["fx"] + win_b["fw"] - 15
            close_y = win_b["fy"] + 12
            if _rect_contains(win_a, close_x, close_y):
                return self._fail(
                    reasons,
                    outcomes,
                    case_name,
                    f"TermB close button ({close_x},{close_y}) occluded by TermA {win_a}",
                )

            self._click_at(wm_probe, close_x, close_y)

            wm_kv = self._wait_kv(
                wm_probe,
                lambda d: int(d.get("windows", "0")) == 1 and self._find_window(d, "TermB") is None,
                timeout=10.0,
            )
            if not wm_kv or int(wm_kv.get("windows", "0")) != 1:
                return self._fail(reasons, outcomes, case_name, f"TermB window was not closed: {wm_kv}")

            # Verify TermB process and its child shell are gone
            ok, rc, out = self._run_cmd_with_rc(
                f"sleep 1; "
                f"if kill -0 {tb_shell_pid} 2>/dev/null; then echo SHELL_ALIVE; else echo SHELL_GONE; fi",
                timeout=self.cmd_timeout,
            )
            if not ok or "SHELL_GONE" not in out:
                return self._fail(reasons, outcomes, case_name, f"TermB child shell {tb_shell_pid} still alive: {out}")

            # Focus TermA and verify it still works cleanly
            win_a = self._find_window(wm_kv, "TermA")
            if not win_a:
                return self._fail(reasons, outcomes, case_name, f"TermA disappeared after TermB closed: {wm_kv}")
            self._click_at(wm_probe, win_a["cx"] + 30, win_a["cy"] + 30)
            ta_kv = self._wait_kv("/tmp/term_a.state", lambda d: d.get("focused") == "1", timeout=6.0)
            if not ta_kv or ta_kv.get("focused") != "1":
                return self._fail(reasons, outcomes, case_name, f"TermA did not refocus after TermB closed: {ta_kv}")

            self._type_ascii_line("sh /tmp/ssurv.sh")
            surv_txt = self._wait_file_contains("/tmp/surv.txt", "SURVIVED", timeout=12.0)
            if not surv_txt or "SURVIVED" not in surv_txt:
                return self._fail(reasons, outcomes, case_name, f"TermA did not survive TermB close: {surv_txt!r}")

            # Clean shutdown of TermA & wm
            ok, rc, out = self._run_cmd_with_rc(
                "kill $(cat /tmp/term_a.pid /tmp/wm.pid 2>/dev/null) 2>/dev/null; "
                "sleep 1; "
                "if [ -e /tmp/wm.sock ]; then echo SOCK_EXISTS; else echo SOCK_GONE; fi",
                timeout=self.cmd_timeout,
            )
            if not ok or "SOCK_GONE" not in out:
                return self._fail(reasons, outcomes, case_name, f"wm socket not cleaned up after shutdown: {out}")
            if not self._send_canary(timeout=self.cmd_timeout):
                return self._fail(reasons, outcomes, case_name, "guest unresponsive after shutdown")
            if not self._observe_check_panic(case_name, reasons):
                return self._fail(reasons, outcomes, case_name, "kernel panic detected")

            outcomes.append({"smp": self.smp, "case": case_name, "status": "PASS"})
            return True, reasons, outcomes
        finally:
            self.close()

    def close(self) -> None:
        if self.qmp is not None:
            try:
                self.qmp.close()
            except Exception:
                pass
            self.qmp = None
        if self.session is not None:
            try:
                self.session.cleanup()
            except Exception:
                pass
            self.session = None


def _kill_active_runners() -> List[str]:
    errs: List[str] = []
    for r in list(_ACTIVE_RUNNERS):
        try:
            r.close()
        except Exception as exc:
            errs.append(str(exc))
    return errs


def _install_signal_handlers() -> None:
    def _handler(signum, _frame):
        _kill_active_runners()
        if signum == signal.SIGINT:
            raise KeyboardInterrupt()
        raise SystemExit(128 + signum)

    for sig in (signal.SIGINT, signal.SIGTERM):
        try:
            signal.signal(sig, _handler)
        except (ValueError, OSError):
            pass


def run_matrix(
    image: Path,
    firmware: Path,
    log: Callable[[str], None] = print,
    build_dir: Optional[Path] = None,
    session_factory: Optional[Callable] = None,
    qmp_factory: Optional[Callable] = None,
    timeout: Optional[float] = None,
    cpus: Optional[Tuple[int, ...]] = None,
) -> Tuple[bool, Dict[int, List[str]]]:
    _install_signal_handlers()
    target_cpus = list(cpus if cpus is not None else CORE_MATRIX)
    reasons: Dict[int, List[str]] = {}
    all_outcomes: List[dict] = []
    archive = None

    if not Path(image).is_file():
        return False, {0: [f"image {image} does not exist"]}
    if not Path(firmware).is_file():
        return False, {0: [f"firmware {firmware} does not exist"]}

    img_before = _sha256(Path(image))
    fw_before = _sha256(Path(firmware))
    if build_dir:
        try:
            from qemutests.harness.result import RunArchive

            archive = RunArchive.create(build_dir=Path(build_dir), suite="terminal-wm")
        except Exception as exc:
            log(f"  [terminal-wm] warning: could not create RunArchive: {exc}")

    ok = True
    for smp in target_cpus:
        log(f"  [terminal-wm] === Running SMP={smp} matrix ===")
        smp_run_dir = (archive.run_dir / f"smp{smp}") if archive else None
        runner = TerminalWmCaseRunner(
            smp=smp,
            image=Path(image),
            firmware=Path(firmware),
            log=log,
            session_factory=session_factory,
            qmp_factory=qmp_factory,
            run_dir=smp_run_dir,
            timeout=timeout,
        )
        _ACTIVE_RUNNERS.append(runner)
        try:
            smp_ok, smp_reasons, smp_outcomes = runner.run_all()
        finally:
            _ACTIVE_RUNNERS.remove(runner)
        reasons[smp] = smp_reasons
        all_outcomes.extend(smp_outcomes)
        if not smp_ok:
            ok = False
            for r in smp_reasons:
                log(f"  [terminal-wm] SMP={smp} FAIL: {r}")
        else:
            log(f"  [terminal-wm] SMP={smp} PASS")

    img_after = _sha256(Path(image))
    fw_after = _sha256(Path(firmware))
    if img_before != img_after:
        reasons[0] = reasons.get(0, []) + ["disk image sha256 changed"]
        ok = False

    if archive is not None:
        try:
            from qemutests.harness.result import RunReport

            report = RunReport(
                schema_version=1,
                run_id=archive.run_dir.name,
                git_revision="unknown",
                git_dirty=False,
                profile=os.environ.get("OS01_PROFILE", "default"),
                suite="terminal-wm",
                request=None,
                declared_ids=None,
                observed_ids=None,
                argv=[],
                cpu_count=target_cpus[-1] if target_cpus else 1,
                memory_mib=512,
                tool_versions={},
                firmware_path=str(firmware),
                firmware_sha256_before=fw_before,
                firmware_sha256_after=fw_after,
                image_path=str(image),
                image_sha256_before=img_before,
                image_sha256_after=img_after,
                utc_started_at=datetime.now(timezone.utc).isoformat(),
                duration_s=0.0,
                runner_exit_code=0 if ok else 1,
                child_exit_code=None,
                stopped_by_runner=False,
                status="PASS" if ok else "FAIL",
                count_unit="case",
                outcomes=all_outcomes,
                stdout_log=str(archive.run_dir / "stdout.log"),
                stderr_log=str(archive.run_dir / "stderr.log"),
            )
            archive.write(report)
        except Exception as exc:
            log(f"  [terminal-wm] warning: failed to write RunReport: {exc}")

    return ok, reasons


def _env_path(name: str) -> Optional[Path]:
    v = os.environ.get(name)
    return Path(v) if v else None


def test_terminal_wm(tester: Optional[Any] = None) -> bool:
    image = _env_path("DISK_IMG") or (Path(tester.disk_img) if tester else None)
    firmware = _env_path("OVMF_FIRMWARE")
    if not image or not Path(image).is_file():
        print("FAIL: DISK_IMG is not a readable file")
        return False
    if not firmware or not Path(firmware).is_file():
        print("FAIL: OVMF_FIRMWARE is not a readable file")
        return False
    build_dir = _env_path("OS01_BUILD_DIR")
    print(f"terminal-wm suite: image={image} firmware={firmware} matrix={CORE_MATRIX}")
    ok, _ = run_matrix(image, firmware, log=print, build_dir=build_dir)
    return ok


def main(argv: Optional[List[str]] = None) -> int:
    ap = argparse.ArgumentParser(description="OS01 GUI-6 Windowed Terminal QEMU E2E suite")
    ap.add_argument("--image", default=os.environ.get("DISK_IMG", "disk.img"))
    ap.add_argument("--firmware", default=os.environ.get("OVMF_FIRMWARE", ""))
    ap.add_argument("--build-dir", default=os.environ.get("OS01_BUILD_DIR"))
    ap.add_argument("--timeout", type=int, default=240)
    ap.add_argument("--cpus", nargs="+", type=int, default=list(CORE_MATRIX))
    args = ap.parse_args(argv)
    if not args.firmware:
        print("ERROR: --firmware or OVMF_FIRMWARE required", file=sys.stderr)
        return 2
    ok, reasons = run_matrix(
        Path(args.image),
        Path(args.firmware),
        build_dir=Path(args.build_dir) if args.build_dir else None,
        timeout=args.timeout,
        cpus=args.cpus,
    )
    if not ok:
        for smp in sorted(reasons):
            for r in reasons[smp]:
                print(f"FAIL [smp={smp}]: {r}", file=sys.stderr)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
