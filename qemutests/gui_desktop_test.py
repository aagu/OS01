#!/usr/bin/env python3
"""OS01 wm + Material shell 的 QEMU 端到端门禁。

宿主侧（``hosttests/cases/test_desktop_suite.c``）穷举文件应用 97 项
焦点顺序、两级目录导航以及模块构建；这里补上只能在真机上证伪的部分：

1. wm 以探针模式启动，确认初始只有纯色底且没有客户端。
2. ``/bin/desktop`` 作为 wm 客户端启动 shell，探针核对 TopBar/TaskBar
   的层、尺寸、预留区与工作区；QMP 截图确认 Material 界面真正画出来了。
3. 键盘导航：TaskBar 获得焦点后 Tab/Shift+Tab 切换焦点环，Enter 打开
   Files / Apps 抽屉，ESC 返回 HOME 并把焦点交还 TaskBar。
4. 纯键盘打开 Terminal、执行 ``help``、ESC 回 HOME，再纯键盘重开
   Terminal 并验证历史输出仍在。
5. 杀掉 shell 后 wm 存活、窗口归零、guest 仍响应且无内核 panic。

设计约束与 GUI 门禁一致：QEMU 一律 ``-snapshot``，镜像 sha256 前后
必须一致；按键/鼠标限速注入；证据（截图、QMP 转录）落进 run archive。

用法::

    python3 qemutests/gui_desktop_test.py --image <disk.img> --firmware <OVMF>
    make PROFILE=x86_64-clang test-qemu SUITE=gui-desktop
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
from pathlib import Path
from typing import Any, Callable, Dict, List, Optional, Tuple

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from qemutests.harness.machine import MachineProfile, MachineSession  # noqa: E402
from qemutests.gui_input_test import qmp_btn_event, qmp_key_event, qmp_rel_event  # noqa: E402
from qemutests.gui_test import (  # noqa: E402
    QmpClient,
    Surface,
    _panic_in,
    _qemu_argv,
    _sha256,
    is_fault_pure_color,
    parse_ppm,
    surface_diff,
)
from qemutests.wm_e2e_test import _parse_kv_file, _parse_win_entry  # noqa: E402

CORE_MATRIX = (1, 2)

KEY_PACE_SECONDS = 0.05
MOUSE_PACE_SECONDS = 0.03
MOUSE_STEP_MAX = 48
SETTLE_SECONDS = 0.8
TAKEOVER_TIMEOUT_SECONDS = 20.0
MIN_DISTINCT_COLORS = 5
MIN_SURFACE_DIFF = 0.02
MIN_MATERIAL_FRACTION = 0.5

# 默认壁纸底色（令牌表 surface_dim），测试用同色纯色 PPM 铺满以便做像素判据。
WALLPAPER_RGB = (216, 210, 228)
CURSOR_BOX_W = 16
CURSOR_BOX_H = 24


def distinct_colors(surface: Surface, step: int = 4) -> int:
    colors = set()
    for y in range(0, surface.height, step):
        for x in range(0, surface.width, step):
            colors.add(surface.pixel(x, y))
    return len(colors)


def material_fraction(surface: Surface, step: int = 4) -> float:
    if surface.height == 0 or surface.width == 0:
        return 0.0
    hit = 0
    total = 0
    for y in range(0, surface.height, step):
        for x in range(0, surface.width, step):
            total += 1
            if surface.pixel(x, y) == WALLPAPER_RGB:
                hit += 1
    return hit / total if total else 0.0


def cursor_visible(surface: Surface) -> bool:
    """屏幕中心窗口里既有比壁纸暗的像素，也有比壁纸亮的像素。"""
    x0 = surface.width // 2
    y0 = surface.height // 2
    darker = False
    lighter = False
    for y in range(y0, min(y0 + CURSOR_BOX_H, surface.height)):
        for x in range(x0, min(x0 + CURSOR_BOX_W, surface.width)):
            r, _, b = surface.pixel(x, y)
            if r < WALLPAPER_RGB[0]:
                darker = True
            if b > WALLPAPER_RGB[2]:
                lighter = True
            if darker and lighter:
                return True
    return False


def region_diff(
    a: Surface, b: Surface, box: Tuple[int, int, int, int], step: int = 2
) -> float:
    """两个画面在矩形区域内的不同像素比例（0..1）。"""
    x0, y0, x1, y1 = box
    x0 = max(0, x0)
    y0 = max(0, y0)
    x1 = min(min(a.width, b.width), x1)
    y1 = min(min(a.height, b.height), y1)
    total = 0
    diff = 0
    for y in range(y0, y1, step):
        for x in range(x0, x1, step):
            total += 1
            if a.pixel(x, y) != b.pixel(x, y):
                diff += 1
    return diff / total if total else 0.0


class DesktopCaseRunner:
    """在单个 SMP 核数上驱动 wm + desktop shell 的 QEMU 场景。"""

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
        self.run_dir = run_dir or Path(tempfile.mkdtemp(prefix=f"os01-gui-desktop-smp{smp}-"))
        self.timeout = timeout if timeout is not None else 240.0
        self.boot_timeout = min(self.timeout, 30.0)
        self.cmd_timeout = min(self.timeout, 15.0)
        self.qmp: Optional[Any] = None
        self.session: Optional[Any] = None

    # ── 底层动作 ──────────────────────────────────────────────────────

    def _wait_shell(self, boot_timeout: Optional[float] = None) -> bool:
        bt = boot_timeout if boot_timeout is not None else self.boot_timeout
        deadline = time.monotonic() + bt
        while time.monotonic() < deadline:
            text = getattr(self.session, "text", "")
            if text.endswith("# ") or "\n# " in text:
                return True
            try:
                self.session.observe(0.1)
            except Exception:
                pass
        return False

    def _serial_text(self) -> str:
        if isinstance(self.session, MachineSession):
            if self.session.serial_log.is_file():
                return self.session.serial_log.read_text(encoding="utf-8", errors="replace")
            return ""
        return getattr(self.session, "text", "")

    def _observe_check_panic(self, label: str, reasons: List[str]) -> bool:
        if isinstance(self.session, MachineSession):
            time.sleep(0.2)
        else:
            try:
                self.session.observe(0.2)
            except Exception:
                pass
        text = self._serial_text()
        if _panic_in(text):
            reasons.append(f"[{label}] kernel panic detected in the serial log")
            return False
        return True

    def _run_cmd_with_rc(self, cmd: str, timeout: float = 10.0) -> Tuple[bool, int, str]:
        if isinstance(self.session, MachineSession):
            try:
                rc, out = self.session.exec_cmd(cmd, timeout=timeout)
                return True, rc, out
            except TimeoutError:
                return False, -1, ""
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
        ok, rc, out = self._run_cmd_with_rc(
            f"if [ -f {guest_path} ]; then cat {guest_path}; else exit 42; fi",
            timeout=timeout,
        )
        if not ok or rc != 0:
            return None
        return _parse_kv_file(out)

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

    def _get_windows(self, kv: Dict[str, str], include_passive: bool = False) -> List[Dict[str, Any]]:
        count = int(kv.get("windows", "0"))
        wins: List[Dict[str, Any]] = []
        for i in range(count):
            raw = kv.get(f"win_{i}")
            if raw:
                w = _parse_win_entry(raw)
                if include_passive or w.get("passive", 0) == 0:
                    wins.append(w)
        return wins

    def _screendump(self, label: str, reasons: Optional[List[str]] = None) -> Optional[Surface]:
        shot_path = self.run_dir / f"{label}.ppm"
        try:
            res = self.qmp.screendump(shot_path)
            if isinstance(res, Surface):
                return res
            return parse_ppm(shot_path.read_bytes())
        except Exception as exc:
            if reasons is not None:
                reasons.append(f"QMP screendump failed at {label}: {exc}")
            return None

    def _wait_surface(
        self,
        label: str,
        timeout: float,
        predicate: Callable[[Surface], bool],
        reasons: Optional[List[str]] = None,
    ) -> Optional[Surface]:
        deadline = time.monotonic() + timeout
        latest: Optional[Surface] = None
        while time.monotonic() < deadline:
            shot = self._screendump(label, reasons)
            if shot is not None:
                latest = shot
                if predicate(shot):
                    return shot
            if not isinstance(self.session, MachineSession):
                try:
                    self.session.observe(0.1)
                except Exception:
                    pass
            time.sleep(0.25)
        return latest

    def _serial_tail(self, limit: int = 1200) -> str:
        try:
            text = self._serial_text()
        except Exception:
            return ""
        if not text:
            return ""
        return " | serial tail: " + text[-limit:].replace("\n", "\\n")

    def _fail(
        self,
        reasons: List[str],
        outcomes: List[dict],
        case_name: str,
        message: str,
    ) -> Tuple[bool, List[str], List[dict]]:
        reason = f"[{case_name}] {message}{self._serial_tail()}"
        reasons.append(reason)
        outcomes.append({"smp": self.smp, "case": case_name,
                         "status": "FAIL", "reason": reason})
        return False, reasons, outcomes

    def _pass(self, outcomes: List[dict], case_name: str, detail: str = "") -> None:
        entry: dict = {"smp": self.smp, "case": case_name, "status": "PASS"}
        if detail:
            entry["detail"] = detail
        outcomes.append(entry)

    def _tap_key(self, qcode: str) -> None:
        self.qmp.input_events([qmp_key_event(True, qcode)])
        time.sleep(KEY_PACE_SECONDS)
        self.qmp.input_events([qmp_key_event(False, qcode)])
        time.sleep(KEY_PACE_SECONDS)

    def _tap_combo_key(self, modifier: str, qcode: str) -> None:
        try:
            self.qmp.input_events([qmp_key_event(True, modifier)])
            time.sleep(KEY_PACE_SECONDS)
            try:
                self.qmp.input_events([qmp_key_event(True, qcode)])
                time.sleep(KEY_PACE_SECONDS)
            finally:
                self.qmp.input_events([qmp_key_event(False, qcode)])
                time.sleep(KEY_PACE_SECONDS)
        finally:
            self.qmp.input_events([qmp_key_event(False, modifier)])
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

    def _move_pointer_to(self, probe: str, target_x: int, target_y: int) -> Optional[Dict[str, str]]:
        kv = self._read_kv_file(probe, timeout=2.0)
        for _ in range(4):
            if kv is None:
                kv = self._read_kv_file(probe, timeout=2.0)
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
            kv = self._read_kv_file(probe, timeout=2.0)
        return kv

    def _click(self, probe: str, x: int, y: int) -> None:
        self._move_pointer_to(probe, x, y)
        time.sleep(0.1)
        self.qmp.input_events([qmp_btn_event(True, "left")])
        time.sleep(MOUSE_PACE_SECONDS)
        self.qmp.input_events([qmp_btn_event(False, "left")])
        time.sleep(0.1)

    # ── 场景 ──────────────────────────────────────────────────────────

    def run_all(self) -> Tuple[bool, List[str], List[dict]]:
        reasons: List[str] = []
        outcomes: List[dict] = []
        self.run_dir.mkdir(parents=True, exist_ok=True)
        probe_nonce = f"gd{self.smp}{uuid.uuid4().hex[:8]}"
        probe = f"/tmp/wm-probe-{probe_nonce}.state"
        sock = "/tmp/gd-wm.sock"
        wmpid = "/tmp/gd-wm.pid"
        shpid = "/tmp/gd-desktop.pid"
        try:
            if self.session_factory:
                qmp_sock = f"/tmp/os01-gd-smp{self.smp}-{uuid.uuid4().hex[:8]}.sock"
                argv = _qemu_argv(str(self.image), str(self.firmware), qmp_sock, smp=self.smp)
                self.session = self.session_factory(
                    argv, self.run_dir, self.timeout, writable_stdin=True
                )
                self.session.start()
                self.qmp = self.qmp_factory(qmp_sock) if self.qmp_factory else QmpClient(qmp_sock, timeout=15.0)
                self.qmp.connect()
            else:
                profile = MachineProfile(
                    arch="x86_64",
                    firmware=str(self.firmware),
                    image=str(self.image),
                    cpus=self.smp,
                    memory="512",
                    snapshot=True,
                    interactive=True,
                    pvpanic=True,
                    extra_qemu_args=["-accel", "tcg"],
                )
                self.session = MachineSession(profile, run_dir=self.run_dir)
                self.session.start()
                self.qmp = self.qmp_factory(str(self.session.qmp_socket)) if self.qmp_factory else self.session.qmp
                if self.qmp_factory:
                    self.qmp.connect()
        except Exception as exc:
            reasons.append(f"QEMU/QMP launch failed: {exc}")
            self.close()
            return False, reasons, outcomes

        try:
            if self.qmp is None:
                reasons.append("QMP connect failed")
                return False, reasons, outcomes

            set_transcript = getattr(self.qmp, "set_transcript", None)
            if set_transcript is not None:
                try:
                    set_transcript(self.run_dir / "qmp-input-events.jsonl")
                except Exception as exc:
                    reasons.append(f"the QMP transcript could not be enabled: {exc}")
                    return False, reasons, outcomes

            case_name = "boot/handshake"
            self.log(f"  [gui-desktop smp={self.smp}] starting {case_name}")
            if isinstance(self.session, MachineSession):
                try:
                    self.session.wait_ready(timeout=self.boot_timeout)
                except TimeoutError:
                    return self._fail(reasons, outcomes, case_name,
                                      "boot timeout before testd ready")
            elif not self._wait_shell():
                return self._fail(reasons, outcomes, case_name,
                                  "boot timeout before the shell prompt")
            ok, rc, _ = self._run_cmd_with_rc("true", timeout=self.cmd_timeout)
            if not ok or rc != 0:
                return self._fail(reasons, outcomes, case_name, "handshake canary failed")
            terminal = self._screendump("01_terminal", reasons)
            if terminal is None:
                return self._fail(reasons, outcomes, case_name,
                                  "screendump failed at terminal")
            if not self._observe_check_panic(case_name, reasons):
                return self._fail(reasons, outcomes, case_name,
                                  reasons[-1] if reasons else "panic")
            self._pass(outcomes, case_name)

            # 启动 wm + 纯色壁纸的 shell。
            ok, rc, _ = self._run_cmd_with_rc(
                f"printf 'P6\\n2 2\\n255\\n"
                f"\\330\\322\\344\\330\\322\\344\\330\\322\\344\\330\\322\\344' "
                f"> /tmp/gd_wp.ppm; rm -f {probe} {sock} {wmpid} {shpid}; "
                f"/bin/wm --socket {sock} --probe {probe_nonce} & "
                f"printf '%s\\n' \"$!\" > {wmpid}",
                timeout=self.cmd_timeout,
            )
            if not ok or rc != 0:
                return self._fail(reasons, outcomes, "wm_start", "failed to start wm")

            kv = self._wait_kv(probe, lambda d: d.get("ready") == "1",
                               timeout=min(self.boot_timeout, TAKEOVER_TIMEOUT_SECONDS))
            if not kv or kv.get("ready") != "1":
                return self._fail(reasons, outcomes, "wm_start",
                                  f"wm probe never became ready: {kv}")

            self._run_cmd_with_rc(
                f"/bin/desktop --socket {sock} --wallpaper /tmp/gd_wp.ppm "
                f"--wallpaper-mode stretch & printf '%s\\n' \"$!\" > {shpid}",
                timeout=self.cmd_timeout,
            )
            kv = self._wait_kv(
                probe,
                lambda d: int(d.get("wallpaper", "0")) == 1
                and int(d.get("windows", "0")) >= 3
                and int(d.get("work_top", "0")) == 32
                and int(d.get("work_bottom", "0")) == 96,
                timeout=TAKEOVER_TIMEOUT_SECONDS,
            )
            if not kv or kv.get("work_top") != "32" or kv.get("work_bottom") != "96":
                return self._fail(reasons, outcomes, "desktop_start",
                                  f"shell panels/wallpaper not mapped: {kv}")
            wins = self._get_windows(kv, include_passive=True)
            by_title = {w.get("title"): w for w in wins}
            top = by_title.get("TopBar")
            task = by_title.get("TaskBar")
            if not top or top.get("layer") != 2 or top.get("zone") != 32:
                return self._fail(reasons, outcomes, "desktop_start",
                                  f"bad TopBar window: {top} ({wins})")
            if not task or task.get("layer") != 2 or task.get("zone") != 96:
                return self._fail(reasons, outcomes, "desktop_start",
                                  f"bad TaskBar window: {task} ({wins})")

            home = self._wait_surface(
                "02_desktop_home", TAKEOVER_TIMEOUT_SECONDS,
                lambda s: material_fraction(s) >= MIN_MATERIAL_FRACTION
                and distinct_colors(s) >= MIN_DISTINCT_COLORS,
                reasons,
            )
            if home is None:
                return self._fail(reasons, outcomes, "desktop_start",
                                  "no screendump after starting the shell")
            fraction = material_fraction(home)
            if fraction < MIN_MATERIAL_FRACTION:
                return self._fail(reasons, outcomes, "desktop_start",
                                  f"wallpaper covers only {fraction:.1%} of the screen")
            if is_fault_pure_color(home):
                return self._fail(reasons, outcomes, "desktop_start",
                                  "the screen shows the fault tool's solid colour")
            colors = distinct_colors(home)
            if colors < MIN_DISTINCT_COLORS:
                return self._fail(reasons, outcomes, "desktop_start",
                                  f"shell screen is not structured: {colors} colours")
            if surface_diff(terminal, home) < MIN_SURFACE_DIFF:
                return self._fail(reasons, outcomes, "desktop_start",
                                  "the screen did not change after starting the shell")
            if not self._observe_check_panic("desktop_start", reasons):
                return self._fail(reasons, outcomes, "desktop_start",
                                  reasons[-1] if reasons else "panic")
            self._pass(outcomes, "desktop_start",
                       f"{colors} distinct colours, background {fraction:.1%}")

            # ── 键盘导航：点击 TaskBar 获得焦点，Tab/Shift+Tab + Enter/Esc ──
            case_name = "desktop_keyboard_navigation"
            self.log(f"  [gui-desktop smp={self.smp}] starting {case_name}")
            time.sleep(SETTLE_SECONDS)
            self._click(probe, home.width // 2, home.height - 48)
            kv = self._wait_kv(
                probe,
                lambda d: int(d.get("focused", "0")) == int(task["id"]),
                timeout=5.0,
            )
            if not kv or int(kv.get("focused", "0")) != int(task["id"]):
                return self._fail(reasons, outcomes, case_name,
                                  f"TaskBar did not take focus after click: {kv}")

            # Tab -> Files 焦点环高亮；Shift+Tab -> 反向落到 Apps。
            self._tap_key("tab")
            time.sleep(SETTLE_SECONDS)
            focus_files = self._screendump("03_focus_files", reasons)
            self._tap_combo_key("shift", "tab")
            time.sleep(SETTLE_SECONDS)
            focus_apps = self._screendump("04_focus_apps", reasons)
            if focus_files is None or focus_apps is None:
                return self._fail(reasons, outcomes, case_name,
                                  "screendump failed during focus navigation")
            if surface_diff(focus_files, focus_apps) < 0.0005:
                return self._fail(reasons, outcomes, case_name,
                                  "Tab / Shift+Tab did not move the focus highlight")

            # Enter on Apps -> Drawer 内容窗口出现。
            self._tap_key("ret")
            kv = self._wait_kv(
                probe,
                lambda d: any("Drawer" in str(w.get("title", ""))
                              for w in self._get_windows(d, include_passive=True)),
                timeout=10.0,
            )
            if not kv or not any("Drawer" in str(w.get("title", ""))
                                 for w in self._get_windows(kv, include_passive=True)):
                return self._fail(reasons, outcomes, case_name,
                                  f"Enter on Apps did not open Drawer: {kv}")
            drawer = self._screendump("05_drawer", reasons)
            if drawer is None or surface_diff(home, drawer) < MIN_SURFACE_DIFF:
                return self._fail(reasons, outcomes, case_name,
                                  "screen did not change when the Drawer opened")

            # Esc -> HOME，内容窗口消失，TaskBar 重新获得焦点。
            self._tap_key("esc")
            kv = self._wait_kv(
                probe,
                lambda d: int(d.get("windows", "0")) == 3
                and int(d.get("focused", "0")) == int(task["id"]),
                timeout=10.0,
            )
            if not kv or int(kv.get("windows", "0")) != 3:
                return self._fail(reasons, outcomes, case_name,
                                  f"Esc did not close Drawer: {kv}")
            if int(kv.get("focused", "0")) != int(task["id"]):
                return self._fail(reasons, outcomes, case_name,
                                  f"TaskBar did not regain focus after Esc: {kv}")
            if not self._observe_check_panic(case_name, reasons):
                return self._fail(reasons, outcomes, case_name,
                                  reasons[-1] if reasons else "panic")
            self._pass(outcomes, case_name)

            # ── 纯键盘打开 Terminal、执行 help、重开保留历史 ──
            case_name = "desktop_terminal_history"
            self.log(f"  [gui-desktop smp={self.smp}] starting {case_name}")
            # 点击 TaskBar 确保焦点，然后 Tab -> Files, Tab -> Terminal, Enter。
            self._click(probe, home.width // 2, home.height - 48)
            self._wait_kv(probe, lambda d: int(d.get("focused", "0")) == int(task["id"]),
                          timeout=5.0)
            self._tap_key("tab")
            self._tap_key("tab")
            self._tap_key("ret")
            kv = self._wait_kv(
                probe,
                lambda d: any("App: Terminal" in str(w.get("title", ""))
                              for w in self._get_windows(d, include_passive=True)),
                timeout=10.0,
            )
            if not kv or not any("App: Terminal" in str(w.get("title", ""))
                                 for w in self._get_windows(kv, include_passive=True)):
                return self._fail(reasons, outcomes, case_name,
                                  f"keyboard did not open Terminal: {kv}")
            term_before = self._screendump("06_terminal_empty", reasons)
            for ch in ("h", "e", "l", "p", "ret"):
                self._tap_key(ch)
            time.sleep(SETTLE_SECONDS)
            term_help = self._wait_surface(
                "07_terminal_help", 5.0,
                lambda s: term_before is not None
                and region_diff(term_before, s, (0, 32, min(s.width, 600), s.height - 96)) > 0.002,
                reasons,
            )
            if term_help is None or term_before is None:
                return self._fail(reasons, outcomes, case_name,
                                  "terminal did not render help output")
            if region_diff(term_before, term_help,
                           (0, 32, min(term_help.width, 600), term_help.height - 96)) <= 0.002:
                return self._fail(reasons, outcomes, case_name,
                                  "typed 'help' Enter produced no visible change")

            # Esc 回 HOME；焦点应留在 TaskBar。
            self._tap_key("esc")
            kv = self._wait_kv(
                probe,
                lambda d: int(d.get("windows", "0")) == 3
                and int(d.get("focused", "0")) == int(task["id"]),
                timeout=10.0,
            )
            if not kv or int(kv.get("windows", "0")) != 3:
                return self._fail(reasons, outcomes, case_name,
                                  f"Esc did not close Terminal: {kv}")
            if int(kv.get("focused", "0")) != int(task["id"]):
                return self._fail(reasons, outcomes, case_name,
                                  f"TaskBar did not regain focus after closing Terminal: {kv}")

            # 纯键盘重开：焦点仍在 Terminal 上，Enter 直接重新打开。
            self._tap_key("ret")
            kv = self._wait_kv(
                probe,
                lambda d: any("App: Terminal" in str(w.get("title", ""))
                              for w in self._get_windows(d, include_passive=True)),
                timeout=10.0,
            )
            if not kv or not any("App: Terminal" in str(w.get("title", ""))
                                 for w in self._get_windows(kv, include_passive=True)):
                return self._fail(reasons, outcomes, case_name,
                                  f"Enter did not reopen Terminal by keyboard: {kv}")
            time.sleep(SETTLE_SECONDS)
            term_reopen = self._screendump("08_terminal_reopened", reasons)
            box = (0, 32, min(term_help.width, 600), term_help.height - 96)
            if term_reopen is None or region_diff(term_help, term_reopen, box) > 0.01:
                return self._fail(reasons, outcomes, case_name,
                                  "terminal history was not preserved across reopen")
            if not self._observe_check_panic(case_name, reasons):
                return self._fail(reasons, outcomes, case_name,
                                  reasons[-1] if reasons else "panic")
            self._pass(outcomes, case_name)

            # ── 杀掉 shell，wm 与 guest 仍然活着 ──
            case_name = "desktop_exit"
            self.log(f"  [gui-desktop smp={self.smp}] starting {case_name}")
            self._run_cmd_with_rc(f"kill $(cat {shpid} 2>/dev/null) 2>/dev/null; true",
                                  timeout=self.cmd_timeout)
            kv = self._wait_kv(
                probe,
                lambda d: int(d.get("windows", "1")) == 0
                and int(d.get("clients", "1")) == 0,
                timeout=10.0,
            )
            if not kv or int(kv.get("windows", "1")) != 0:
                return self._fail(reasons, outcomes, case_name,
                                  f"shell windows were not reclaimed: {kv}")
            ok, rc, _ = self._run_cmd_with_rc("true", timeout=self.cmd_timeout)
            if not ok or rc != 0:
                return self._fail(reasons, outcomes, case_name,
                                  "the guest stopped answering after the shell exited")
            if not self._observe_check_panic(case_name, reasons):
                return self._fail(reasons, outcomes, case_name,
                                  reasons[-1] if reasons else "panic")
            self._pass(outcomes, case_name)
            return True, reasons, outcomes
        finally:
            self._run_cmd_with_rc(
                f"kill $(cat {shpid} {wmpid} 2>/dev/null) 2>/dev/null; "
                f"sleep 1; rm -f {probe} {sock} {wmpid} {shpid} /tmp/gd_wp.ppm",
                timeout=min(self.cmd_timeout, 5.0),
            )
            self.close()

    @property
    def child_pid(self) -> Optional[int]:
        session = self.session
        if session is None:
            return None
        try:
            return getattr(session, "child_pid", None)
        except Exception:
            return None

    def close(self) -> None:
        errors: List[str] = []
        if self.qmp is not None:
            qmp, self.qmp = self.qmp, None
            if not (isinstance(self.session, MachineSession) and qmp is self.session.qmp):
                try:
                    qmp.close()
                except Exception as exc:
                    errors.append(f"QMP close failed: {exc}")
        if self.session is not None:
            session, self.session = self.session, None
            try:
                if isinstance(session, MachineSession):
                    session.stop()
                else:
                    session.close()
            except Exception as exc:
                errors.append(f"QEMU session close failed: {exc}")
        for err in errors:
            print(f"  [gui-desktop] WARNING: {err}", file=sys.stderr)


_ACTIVE_RUNNERS: List["DesktopCaseRunner"] = []


def _kill_active_runners() -> List[str]:
    errors: List[str] = []
    for runner in list(_ACTIVE_RUNNERS):
        pid = runner.child_pid
        if not pid:
            continue
        try:
            os.killpg(pid, signal.SIGKILL)
        except (ProcessLookupError, PermissionError, OSError) as exc:
            errors.append(f"could not SIGKILL the QEMU process group {pid}: {exc}")
    return errors


def _install_signal_handlers() -> None:
    def _handler(signum, _frame):
        for err in _kill_active_runners():
            print(f"  [gui-desktop] WARNING: {err}", file=sys.stderr)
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

            archive = RunArchive.create(build_dir=Path(build_dir), suite="gui-desktop")
        except Exception as exc:
            log(f"  [gui-desktop] warning: could not create RunArchive: {exc}")

    ok = True
    for smp in target_cpus:
        log(f"  [gui-desktop] === Running SMP={smp} matrix ===")
        smp_run_dir = (archive.run_dir / f"smp{smp}") if archive else None
        runner = DesktopCaseRunner(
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
                log(f"  [gui-desktop] SMP={smp} FAIL: {r}")
        else:
            log(f"  [gui-desktop] SMP={smp} PASS")

    for req_smp in target_cpus:
        if req_smp not in reasons:
            reasons[req_smp] = reasons.get(req_smp, []) + [
                f"SMP={req_smp} missing from matrix execution"
            ]
            ok = False
    if list(target_cpus) != list(CORE_MATRIX):
        log(f"  [gui-desktop] note: the SMP matrix was narrowed to {target_cpus} "
            f"(the canonical matrix is {list(CORE_MATRIX)})")

    img_after = _sha256(Path(image))
    fw_after = _sha256(Path(firmware))
    if img_before != img_after:
        reasons[0] = reasons.get(0, []) + ["disk image sha256 changed after snapshot execution"]
        ok = False

    if archive is not None:
        from qemutests.boot_suite import write_suite_report

        write_suite_report(
            archive,
            suite="gui-desktop",
            argv=[],
            profile=os.environ.get("OS01_PROFILE", "default"),
            session=None,
            started_monotonic=time.monotonic(),
            status="PASS" if ok else "FAIL",
            runner_exit_code=0 if ok else 1,
            errors=[],
            cpu=target_cpus[-1] if target_cpus else 1,
            memory_mib=512,
            firmware=firmware,
            image=image,
            firmware_sha256_before=fw_before,
            image_sha256_before=img_before,
            firmware_sha256_after=fw_after,
            image_sha256_after=img_after,
            stopped_by_runner=False,
            count_unit="case",
            outcomes=all_outcomes,
            skip_git=True,
            warn_only=True,
        )

    return ok, reasons


def _env_path(name: str) -> Optional[Path]:
    v = os.environ.get(name)
    return Path(v) if v else None


def test_gui_desktop(tester: Optional[Any] = None) -> bool:
    image = _env_path("DISK_IMG") or (Path(tester.disk_img) if tester else None)
    firmware = _env_path("OVMF_FIRMWARE")
    if not image or not Path(image).is_file():
        print("FAIL: DISK_IMG is not a readable file")
        return False
    if not firmware or not Path(firmware).is_file():
        print("FAIL: OVMF_FIRMWARE is not a readable file")
        return False
    build_dir = _env_path("OS01_BUILD_DIR")
    print(f"gui-desktop suite: image={image} firmware={firmware} matrix={CORE_MATRIX}")
    ok, _ = run_matrix(image, firmware, log=print, build_dir=build_dir)
    return ok


def main(argv: Optional[List[str]] = None) -> int:
    ap = argparse.ArgumentParser(description="OS01 wm shell QEMU suite")
    ap.add_argument("--image", default=os.environ.get("DISK_IMG", "disk.img"))
    ap.add_argument("--firmware", default=os.environ.get("OVMF_FIRMWARE", ""))
    ap.add_argument("--build-dir", default=os.environ.get("OS01_BUILD_DIR"))
    ap.add_argument("--timeout", type=int, default=240)
    ap.add_argument("--cpus", nargs="+", type=int, default=list(CORE_MATRIX))
    args = ap.parse_args(argv)
    if not args.firmware:
        print("ERROR: --firmware or OVMF_FIRMWARE required", file=sys.stderr)
        return 2
    try:
        ok, reasons = run_matrix(
            Path(args.image),
            Path(args.firmware),
            build_dir=Path(args.build_dir) if args.build_dir else None,
            timeout=args.timeout,
            cpus=args.cpus,
        )
    except KeyboardInterrupt:
        print("gui-desktop suite: interrupted", file=sys.stderr)
        return 130
    if not ok:
        for smp in sorted(reasons):
            for r in reasons[smp]:
                print(f"FAIL [smp={smp}]: {r}", file=sys.stderr)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
