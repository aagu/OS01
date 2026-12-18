#!/usr/bin/env python3
"""OS01 GUI-5c Window Server + 合成器 (user/wm) QEMU 端到端门禁。

覆盖规格 §9 与实施计划 Commit 6 的 7 个真机端到端验证步骤（SMP=1 与 SMP=2）：
1. 启动 /bin/wm 独占显示，运行 wm_demo --probe-bypass 验证 /dev/fb 与 /dev/gfx0 旁路均返回 EACCES。
2. 同时启动 3 个独立客户端进程（wm_demo、wm_gui_app、desktop --windowed），验证多窗口重叠渲染。
3. QMP 鼠标移动与左键点击下层窗口，验证 Z-order 提升与焦点切换。
4. QMP 鼠标拖拽标题栏移动与拖拽右下角手柄缩放，验证 CONFIGURE + COMMIT 新尺寸。
5. QMP 键盘事件投递与 wm_demo --grab-on-key 申请/释放 grab。
6. kill -9 (SIGKILL) 杀掉前台客户端，验证 wm 存活、窗口回收、焦点回落与下层重绘。
7. 优雅停止 /bin/wm，验证 /tmp/wm.sock 清理、显示租约归还与无内核 panic。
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
KEY_PACE_SECONDS = 0.05
MOUSE_PACE_SECONDS = 0.03
MOUSE_STEP_MAX = 48
STARTUP_TIMEOUT_SECONDS = 20.0
MIN_DISTINCT_COLORS = 5
MIN_SURFACE_DIFF = 0.01

_ACTIVE_RUNNERS: List["WmCaseRunner"] = []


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


def _find_exposed_point(wins: List[Dict[str, Any]], target_idx: int) -> Tuple[int, int]:
    """在 target_idx 窗口的 frame_rect 内寻找不被更上层窗口遮挡的点击坐标。"""
    target = wins[target_idx]
    upper = wins[target_idx + 1 :]
    candidates = [
        (target["fx"] + 10, target["fy"] + 10),
        (target["cx"] + 10, target["cy"] + 10),
        (target["fx"] + 4, target["fy"] + target["fh"] // 2),
        (target["fx"] + target["fw"] // 2, target["fy"] + 10),
        (target["cx"] + target["cw"] // 2, target["cy"] + target["ch"] // 2),
    ]
    for px, py in candidates:
        if _rect_contains(target, px, py) and not any(_rect_contains(u, px, py) for u in upper):
            return px, py
    for py in range(target["fy"] + 6, target["fy"] + target["fh"] - 4, 12):
        for px in range(target["fx"] + 6, target["fx"] + target["fw"] - 4, 12):
            if not any(_rect_contains(u, px, py) for u in upper):
                return px, py
    return target["fx"] + 10, target["fy"] + 10


class WmCaseRunner:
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
        self.run_dir = run_dir or Path(tempfile.mkdtemp(prefix=f"os01-wm-smp{smp}-"))
        self.timeout = timeout if timeout is not None else 240.0
        self.boot_timeout = min(self.timeout, 30.0)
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

    def _read_kv_file(self, guest_path: str, timeout: float = 3.0) -> Optional[Dict[str, str]]:
        nonce = f"KV_{self.smp}_{time.time_ns()}"
        cmd = (
            f"if [ -f {guest_path} ]; then "
            f"printf '__KV_B_%s__\\n' {nonce}; cat {guest_path}; printf '\\n__KV_E_%s__\\n' {nonce}; "
            f"fi\n"
        ).encode()
        offset_before = len(self.session.text)
        self.session.send(cmd)
        pat = re.compile(
            rf"__KV_B_{re.escape(nonce)}__\r?\n(.*?)\r?\n__KV_E_{re.escape(nonce)}__",
            re.DOTALL,
        )
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            m = pat.search(self.session.text[offset_before:])
            if m:
                return _parse_kv_file(m.group(1))
            try:
                self.session.observe(0.05)
            except Exception:
                pass
        return None

    def _wait_kv(
        self,
        guest_path: str,
        predicate: Callable[[Dict[str, str]], bool],
        timeout: float = 10.0,
    ) -> Optional[Dict[str, str]]:
        deadline = time.monotonic() + timeout
        last: Optional[Dict[str, str]] = None
        while time.monotonic() < deadline:
            kv = self._read_kv_file(guest_path, timeout=min(2.0, timeout))
            if kv is not None:
                last = kv
                if predicate(kv):
                    return kv
            time.sleep(0.1)
        return last

    def _get_wm_windows(self, wm_kv: Dict[str, str]) -> List[Dict[str, Any]]:
        count = int(wm_kv.get("windows", "0"))
        wins: List[Dict[str, Any]] = []
        for i in range(count):
            raw = wm_kv.get(f"win_{i}")
            if raw:
                wins.append(_parse_win_entry(raw))
        return wins

    def _screendump(self, label: str, reasons: Optional[List[str]] = None) -> Optional[Surface]:
        shot_path = self.run_dir / f"{label}.ppm"
        try:
            return self.qmp.screendump(shot_path)
        except Exception as exc:
            if reasons is not None:
                reasons.append(f"QMP screendump failed at {label}: {exc}")
            return None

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
        """基于 wm 探针上报的实时 ptr_x/ptr_y 闭环移动指针到目标坐标。"""
        kv = self._read_kv_file(wm_probe_path, timeout=2.0)
        for _ in range(4):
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
            time.sleep(0.15)
            kv = self._read_kv_file(wm_probe_path, timeout=2.0)
        return kv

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
        qmp_sock = f"/tmp/os01-wm-smp{self.smp}-{uuid.uuid4().hex[:8]}.sock"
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

            # ── 0. Boot & handshake ──
            case_name = "boot/handshake"
            self.log(f"  [wm smp={self.smp}] {case_name}")
            if not self._wait_shell() or not self._send_canary(timeout=self.cmd_timeout):
                return self._fail(reasons, outcomes, case_name, "boot/shell handshake failed")
            terminal_shot = self._screendump("01_terminal", reasons)
            if terminal_shot is None:
                return self._fail(reasons, outcomes, case_name, "initial screendump failed")
            outcomes.append({"smp": self.smp, "case": case_name, "status": "PASS"})

            # ── 1. Start /bin/wm & verify bypass denial (EACCES) ──
            case_name = "wm_start_and_bypass_denial"
            self.log(f"  [wm smp={self.smp}] {case_name}")
            wm_nonce = f"wm{self.smp}_{int(time.time())}"
            wm_probe = f"/tmp/wm-probe-{wm_nonce}.state"
            ok, rc, _ = self._run_cmd_with_rc(
                f"/bin/wm --probe {wm_nonce} & printf '%s\\n' \"$!\" > /tmp/wm.pid",
                timeout=self.cmd_timeout,
            )
            if not ok or rc != 0:
                return self._fail(reasons, outcomes, case_name, f"failed to launch /bin/wm (ok={ok}, rc={rc})")
            wm_kv = self._wait_kv(wm_probe, lambda d: d.get("ready") == "1", timeout=STARTUP_TIMEOUT_SECONDS)
            if not wm_kv or wm_kv.get("ready") != "1":
                return self._fail(reasons, outcomes, case_name, "wm did not become ready")

            ok, rc, _ = self._run_cmd_with_rc(
                "/bin/wm_demo --probe-bypass /tmp/wm_bypass.state", timeout=self.cmd_timeout
            )
            if not ok or rc != 0:
                return self._fail(reasons, outcomes, case_name, f"wm_demo --probe-bypass failed (ok={ok}, rc={rc})")
            bypass_kv = self._read_kv_file("/tmp/wm_bypass.state", timeout=3.0)
            if not bypass_kv or bypass_kv.get("all_eacces") != "1":
                return self._fail(reasons, outcomes, case_name, f"bypass denial failed: {bypass_kv}")
            outcomes.append({"smp": self.smp, "case": case_name, "status": "PASS"})

            # ── 2. Start 3 clients simultaneously ──
            case_name = "wm_three_clients_overlap"
            self.log(f"  [wm smp={self.smp}] {case_name}")
            for cmd in (
                "/bin/wm_demo --title DemoA --color 0x2266CC --width 260 --height 180 "
                "--grab-on-key --probe /tmp/demo_a.state & printf '%s\\n' \"$!\" > /tmp/demo_a.pid",
                "/bin/wm_gui_app --title GuiApp --width 280 --height 180 "
                "--probe /tmp/gui_b.state & printf '%s\\n' \"$!\" > /tmp/gui_b.pid",
                "/bin/desktop --windowed --width 520 --height 360 "
                "& printf '%s\\n' \"$!\" > /tmp/desk_c.pid",
            ):
                ok, rc, _ = self._run_cmd_with_rc(cmd, timeout=self.cmd_timeout)
                if not ok or rc != 0:
                    return self._fail(reasons, outcomes, case_name, f"failed to launch client: {cmd}")

            wm_kv = self._wait_kv(
                wm_probe,
                lambda d: int(d.get("windows", "0")) >= 3 and int(d.get("clients", "0")) >= 3,
                timeout=STARTUP_TIMEOUT_SECONDS,
            )
            if not wm_kv or int(wm_kv.get("windows", "0")) < 3:
                return self._fail(reasons, outcomes, case_name, f"expected 3 mapped windows, got {wm_kv}")

            demo_kv = self._wait_kv("/tmp/demo_a.state", lambda d: d.get("ready") == "1", timeout=10.0)
            gui_kv = self._wait_kv("/tmp/gui_b.state", lambda d: d.get("ready") == "1", timeout=10.0)
            if not demo_kv or demo_kv.get("ready") != "1" or not gui_kv or gui_kv.get("ready") != "1":
                return self._fail(reasons, outcomes, case_name, f"client probes not ready: demo={demo_kv} gui={gui_kv}")

            time.sleep(0.5)
            shot_three = self._screendump("02_three_windows", reasons)
            if shot_three is None or is_fault_pure_color(shot_three):
                return self._fail(reasons, outcomes, case_name, "invalid screendump with 3 windows")
            if _distinct_colors(shot_three) < MIN_DISTINCT_COLORS:
                return self._fail(reasons, outcomes, case_name, "3-window screendump lacks distinct colors")
            if surface_diff(terminal_shot, shot_three) < MIN_SURFACE_DIFF:
                return self._fail(reasons, outcomes, case_name, "screen did not change after launching 3 windows")
            outcomes.append({"smp": self.smp, "case": case_name, "status": "PASS"})

            # ── 3. Pointer click lower window -> Z-order raise & focus switch ──
            case_name = "wm_zorder_raise_and_focus"
            self.log(f"  [wm smp={self.smp}] {case_name}")
            wins = self._get_wm_windows(wm_kv)
            # 找到下层 DemoA（若已在顶层则点击 win_0 触发切换后再点回 DemoA）
            demo_idx = next((i for i, w in enumerate(wins) if w.get("title") == "DemoA"), 0)
            if demo_idx == len(wins) - 1 and len(wins) >= 2:
                # 先点 win_0 让它置顶
                tx0, ty0 = _find_exposed_point(wins, 0)
                self._move_pointer_to(wm_probe, tx0, ty0)
                self.qmp.input_events([qmp_btn_event(True, "left")])
                time.sleep(0.08)
                self.qmp.input_events([qmp_btn_event(False, "left")])
                wm_kv = self._wait_kv(wm_probe, lambda d: int(d.get("focused", "0")) == wins[0]["id"], timeout=5.0)
                wins = self._get_wm_windows(wm_kv)
                demo_idx = next((i for i, w in enumerate(wins) if w.get("title") == "DemoA"), 0)

            demo_id = wins[demo_idx]["id"]
            tx, ty = _find_exposed_point(wins, demo_idx)
            self._move_pointer_to(wm_probe, tx, ty)
            self.qmp.input_events([qmp_btn_event(True, "left")])
            time.sleep(0.08)
            self.qmp.input_events([qmp_btn_event(False, "left")])

            wm_kv = self._wait_kv(
                wm_probe,
                lambda d: int(d.get("focused", "0")) == demo_id,
                timeout=6.0,
            )
            if not wm_kv or int(wm_kv.get("focused", "0")) != demo_id:
                return self._fail(reasons, outcomes, case_name, f"click did not focus DemoA (id={demo_id}): {wm_kv}")
            wins = self._get_wm_windows(wm_kv)
            if not wins or wins[-1]["id"] != demo_id:
                return self._fail(reasons, outcomes, case_name, f"DemoA not raised to top: {wins}")

            shot_raised = self._screendump("03_raise_focus", reasons)
            if shot_raised is None or surface_diff(shot_three, shot_raised) < 0.002:
                return self._fail(reasons, outcomes, case_name, "screen did not reflect Z-order raise")
            outcomes.append({"smp": self.smp, "case": case_name, "status": "PASS"})

            # ── 4. Drag titlebar move + drag bottom-right resize grip ──
            case_name = "wm_move_and_resize"
            self.log(f"  [wm smp={self.smp}] {case_name}")
            top_win = wins[-1]
            orig_fx, orig_fy = top_win["fx"], top_win["fy"]
            orig_cw, orig_ch = top_win["cw"], top_win["ch"]

            # 标题栏中点拖拽移动 (+48, +32)
            self._move_pointer_to(wm_probe, orig_fx + top_win["fw"] // 2, orig_fy + 12)
            self.qmp.input_events([qmp_btn_event(True, "left")])
            time.sleep(0.08)
            self._move_rel(48, 32)
            time.sleep(0.08)
            self.qmp.input_events([qmp_btn_event(False, "left")])

            wm_kv = self._wait_kv(
                wm_probe,
                lambda d: any(
                    _parse_win_entry(d.get(f"win_{i}", "")).get("id") == demo_id
                    and _parse_win_entry(d.get(f"win_{i}", "")).get("fx") != orig_fx
                    for i in range(int(d.get("windows", "0")))
                ),
                timeout=6.0,
            )
            wins = self._get_wm_windows(wm_kv) if wm_kv else []
            moved = next((w for w in wins if w["id"] == demo_id), None)
            if not moved or (moved["fx"] == orig_fx and moved["fy"] == orig_fy):
                return self._fail(reasons, outcomes, case_name, f"titlebar drag did not move window: {moved}")

            # 右下角手柄拖拽缩放 (+40, +30)
            grip_x = moved["fx"] + moved["fw"] - 4
            grip_y = moved["fy"] + moved["fh"] - 4
            self._move_pointer_to(wm_probe, grip_x, grip_y)
            self.qmp.input_events([qmp_btn_event(True, "left")])
            time.sleep(0.08)
            self._move_rel(40, 30)
            time.sleep(0.08)
            self.qmp.input_events([qmp_btn_event(False, "left")])

            wm_kv = self._wait_kv(
                wm_probe,
                lambda d: any(
                    _parse_win_entry(d.get(f"win_{i}", "")).get("id") == demo_id
                    and _parse_win_entry(d.get(f"win_{i}", "")).get("cw", 0) > orig_cw
                    for i in range(int(d.get("windows", "0")))
                ),
                timeout=8.0,
            )
            wins = self._get_wm_windows(wm_kv) if wm_kv else []
            resized = next((w for w in wins if w["id"] == demo_id), None)
            if not resized or resized["cw"] <= orig_cw or resized["ch"] <= orig_ch:
                return self._fail(reasons, outcomes, case_name, f"resize drag did not commit new size: {resized}")

            demo_kv = self._wait_kv(
                "/tmp/demo_a.state",
                lambda d: int(d.get("width", "0")) > orig_cw,
                timeout=5.0,
            )
            if not demo_kv or int(demo_kv.get("width", "0")) <= orig_cw:
                return self._fail(reasons, outcomes, case_name, f"client probe did not observe resize: {demo_kv}")

            shot_resized = self._screendump("04_move_resize", reasons)
            if shot_resized is None:
                return self._fail(reasons, outcomes, case_name, "screendump failed after move/resize")
            outcomes.append({"smp": self.smp, "case": case_name, "status": "PASS"})

            # ── 5. Keyboard delivery & grab-on-key ('g' grab, 'u' release) ──
            case_name = "wm_keyboard_and_grab"
            self.log(f"  [wm smp={self.smp}] {case_name}")
            prev_keys = int(demo_kv.get("key", "0"))
            self._tap_key("a")
            demo_kv = self._wait_kv(
                "/tmp/demo_a.state",
                lambda d: int(d.get("key", "0")) > prev_keys,
                timeout=5.0,
            )
            if not demo_kv or int(demo_kv.get("key", "0")) <= prev_keys:
                return self._fail(reasons, outcomes, case_name, f"focused client did not receive key 'a': {demo_kv}")

            self._tap_key("g")
            wm_kv = self._wait_kv(
                wm_probe,
                lambda d: int(d.get("pointer_grab", "0")) == demo_id and int(d.get("keyboard_grab", "0")) == demo_id,
                timeout=5.0,
            )
            if not wm_kv or int(wm_kv.get("pointer_grab", "0")) != demo_id:
                return self._fail(reasons, outcomes, case_name, f"grab-on-key 'g' failed in wm: {wm_kv}")

            self._tap_key("u")
            wm_kv = self._wait_kv(
                wm_probe,
                lambda d: int(d.get("pointer_grab", "0")) == 0 and int(d.get("keyboard_grab", "0")) == 0,
                timeout=5.0,
            )
            if not wm_kv or int(wm_kv.get("pointer_grab", "0")) != 0:
                return self._fail(reasons, outcomes, case_name, f"release grab 'u' failed in wm: {wm_kv}")
            outcomes.append({"smp": self.smp, "case": case_name, "status": "PASS"})


            # ── 5b. Event-driven idle zero-spin check (WB-1) ──
            case_name = "wm_idle_zero_spin"
            self.log(f"  [wm smp={self.smp}] {case_name}")
            idle_kv0 = self._read_kv_file(wm_probe, timeout=3.0)
            if not idle_kv0 or "loop_wakes" not in idle_kv0:
                return self._fail(reasons, outcomes, case_name, f"missing loop_wakes in wm probe: {idle_kv0}")
            wakes_before = int(idle_kv0["loop_wakes"])
            ptr_before_x = int(idle_kv0.get("ptr_x", "0"))
            time.sleep(0.30)
            # Trigger a single probe refresh via small pointer nudge
            self._move_rel(4, 0)
            idle_kv1 = self._wait_kv(
                wm_probe,
                lambda d: int(d.get("ptr_x", "0")) != ptr_before_x,
                timeout=4.0,
            )
            if not idle_kv1 or "loop_wakes" not in idle_kv1:
                return self._fail(reasons, outcomes, case_name, f"probe did not refresh after idle nudge: {idle_kv1}")
            wakes_after = int(idle_kv1["loop_wakes"])
            wake_delta = wakes_after - wakes_before
            if wake_delta > 3:
                return self._fail(
                    reasons,
                    outcomes,
                    case_name,
                    f"idle 300ms wake_delta={wake_delta} > 3 (before={wakes_before}, after={wakes_after})",
                )
            outcomes.append({"smp": self.smp, "case": case_name, "status": "PASS"})

            # ── 6. SIGKILL foreground client -> wm survives & focus falls back ──
            case_name = "wm_sigkill_reclaim"
            self.log(f"  [wm smp={self.smp}] {case_name}")
            ok, rc, _ = self._run_cmd_with_rc(
                "kill -9 $(cat /tmp/demo_a.pid 2>/dev/null) 2>/dev/null; printf ok",
                timeout=self.cmd_timeout,
            )
            if not ok:
                return self._fail(reasons, outcomes, case_name, "failed to send SIGKILL to DemoA")
            wm_kv = self._wait_kv(
                wm_probe,
                lambda d: int(d.get("windows", "0")) == 2
                and int(d.get("clients", "0")) == 2
                and int(d.get("focused", "0")) not in (0, demo_id),
                timeout=8.0,
            )
            if not wm_kv or int(wm_kv.get("windows", "0")) != 2:
                return self._fail(reasons, outcomes, case_name, f"wm did not reclaim DemoA after SIGKILL: {wm_kv}")

            shot_killed = self._screendump("05_after_sigkill", reasons)
            if shot_killed is None or surface_diff(shot_resized, shot_killed) < 0.002:
                return self._fail(reasons, outcomes, case_name, "screen did not repaint after client SIGKILL")
            outcomes.append({"smp": self.smp, "case": case_name, "status": "PASS"})

            # ── 7. Graceful shutdown & lease return ──
            case_name = "wm_graceful_shutdown"
            self.log(f"  [wm smp={self.smp}] {case_name}")
            ok, rc, _ = self._run_cmd_with_rc(
                "kill $(cat /tmp/gui_b.pid /tmp/desk_c.pid /tmp/wm.pid 2>/dev/null) 2>/dev/null; "
                "sleep 1; "
                "if [ -e /tmp/wm.sock ]; then echo SOCK_EXISTS; else echo SOCK_GONE; fi",
                timeout=self.cmd_timeout,
            )
            if not ok or "SOCK_GONE" not in _:
                return self._fail(reasons, outcomes, case_name, f"wm socket not cleaned up after shutdown (ok={ok})")

            # 确认显示租约已归还（/bin/desktop smoke 可正常跑通且无 panic）
            ok, rc, _ = self._run_cmd_with_rc("/bin/desktop smoke", timeout=self.cmd_timeout)
            if not ok or rc != 0:
                return self._fail(reasons, outcomes, case_name, f"post-wm desktop smoke failed (ok={ok}, rc={rc})")
            if not self._send_canary(timeout=self.cmd_timeout):
                return self._fail(reasons, outcomes, case_name, "guest unresponsive after wm shutdown")
            if not self._observe_check_panic(case_name, reasons):
                return self._fail(reasons, outcomes, case_name, "kernel panic detected")
            outcomes.append({"smp": self.smp, "case": case_name, "status": "PASS"})
            if not self.session_factory and testchan_log.exists():
                v2_res = TestChanReader(testchan_log).finish()
                for perr in v2_res.errors:
                    reasons.append(f"testchan v2 {perr.kind}: {perr.detail}")
                if v2_res.failure_class:
                    reasons.append(f"testchan v2 failure_class={v2_res.failure_class}")
                if reasons:
                    return False, reasons, outcomes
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

            archive = RunArchive.create(build_dir=Path(build_dir), suite="wm")
        except Exception as exc:
            log(f"  [wm] warning: could not create RunArchive: {exc}")

    ok = True
    for smp in target_cpus:
        log(f"  [wm] === Running SMP={smp} matrix ===")
        smp_run_dir = (archive.run_dir / f"smp{smp}") if archive else None
        runner = WmCaseRunner(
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
                log(f"  [wm] SMP={smp} FAIL: {r}")
        else:
            log(f"  [wm] SMP={smp} PASS")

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
                suite="wm",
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
            log(f"  [wm] warning: failed to write RunReport: {exc}")

    return ok, reasons


def _env_path(name: str) -> Optional[Path]:
    v = os.environ.get(name)
    return Path(v) if v else None


def test_wm(tester: Optional[Any] = None) -> bool:
    image = _env_path("DISK_IMG") or (Path(tester.disk_img) if tester else None)
    firmware = _env_path("OVMF_FIRMWARE")
    if not image or not Path(image).is_file():
        print("FAIL: DISK_IMG is not a readable file")
        return False
    if not firmware or not Path(firmware).is_file():
        print("FAIL: OVMF_FIRMWARE is not a readable file")
        return False
    build_dir = _env_path("OS01_BUILD_DIR")
    print(f"wm suite: image={image} firmware={firmware} matrix={CORE_MATRIX}")
    ok, _ = run_matrix(image, firmware, log=print, build_dir=build_dir)
    return ok


def main(argv: Optional[List[str]] = None) -> int:
    ap = argparse.ArgumentParser(description="OS01 GUI-5c Window Server QEMU E2E suite")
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
