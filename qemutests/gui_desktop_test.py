#!/usr/bin/env python3
"""OS01 wm + Material shell 的 QEMU 端到端门禁。

宿主侧（``hosttests/cases/test_desktop_suite.c``）穷举文件应用 97 项
焦点顺序、两级目录导航以及模块构建；这里补上只能在真机上证伪的部分：

1. wm 以探针模式启动，确认初始只有纯色底且没有客户端。
2. ``/bin/wm_shell`` 作为 wm 客户端启动三形态 M3 shell，探针核对
   ``wm_shell.topbar``（TOP/32）、``wm_shell.dock``（TOP/62）、
   ``wm_shell.status_pill``（TOP/0）与 ``Wallpaper`` 的层、尺寸与工作区；
   QMP 截图确认 Material 3 界面真正画出来了。
3. 键盘与浮层交互：点击 ``wm_shell.dock`` 获得焦点，打开 ``wm_shell.launcher``
   浮层并验证画面变化，ESC 关闭浮层回到桌面基础面板。
4. 杀掉 shell 后 wm 存活、窗口归零、guest 仍响应且无内核 panic。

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
from qemutests.harness.gfx_display import (  # noqa: E402
    is_fault_pure_color,
    sha256_file as _sha256,
    surface_diff,
    x86_gui_qemu_argv as _qemu_argv,
)
from qemutests.harness.machine import MachineProfile, MachineSession  # noqa: E402
from qemutests.harness.observe import panic_in as _panic_in  # noqa: E402
from qemutests.harness.ppm import Surface, parse_ppm  # noqa: E402
from qemutests.harness.qmp import QmpClient  # noqa: E402
from qemutests.harness.qmp_input import qmp_btn_event, qmp_key_event, qmp_rel_event  # noqa: E402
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

    def _catalog_cleanup(self, home: str, wm_pid: str, sock: str, wm_probe: str) -> None:
        self._run_cmd_with_rc(
            f"p=$(cat {wm_pid} 2>/dev/null); if [ -n \"$p\" ]; then kill $p 2>/dev/null; fi; "
            "sp=\"\"; if [ -f /tmp/sample.state ]; then "
            "while IFS='=' read -r k v; do if [ \"$k\" = pid ]; then sp=\"$v\"; fi; done < /tmp/sample.state; fi; "
            "if [ -n \"$sp\" ]; then kill $sp 2>/dev/null; fi; "
            "killall wm_shell shell_probe gui_catalog_probe 2>/dev/null; "
            f"rm -rf {home} {wm_probe} {wm_pid} {sock} /tmp/shell.state /tmp/sample.state "
            "/usr/share/applications/sample.app /usr/share/applications/icons/sample.argb; "
            "rmdir /usr/share/applications/icons 2>/dev/null; true",
            timeout=min(self.cmd_timeout, 5.0),
        )

    def _run_catalog_scenario(self, reasons: List[str], outcomes: List[dict]) -> bool:
        case_name = "desktop_app_catalog"
        self.log(f"  [gui-desktop smp={self.smp}] starting {case_name}")
        sock = "/tmp/gc-wm.sock"
        wm_pid = "/tmp/gc-wm.pid"
        home = "/tmp/gui-home"
        shell_state = "/tmp/shell.state"
        sample_state = "/tmp/sample.state"
        nonce = f"gc{self.smp}{uuid.uuid4().hex[:8]}"
        wm_probe = f"/tmp/wm-probe-{nonce}.state"

        # Stop the previous WM and wait for its process to disappear.
        self._run_cmd_with_rc(
            "p=$(cat /tmp/gd-wm.pid 2>/dev/null); if [ -n \"$p\" ]; then kill $p 2>/dev/null; "
            "n=0; while kill -0 $p 2>/dev/null && [ $n -lt 20 ]; do sleep 0.1; n=$((n+1)); done; fi; true",
            timeout=self.cmd_timeout,
        )
        ok, rc, out = self._run_cmd_with_rc(
            "test -x /bin/gui_catalog_probe && test -x /bin/shell_probe && "
            "test -f /opt/test/sample.app && test -f /opt/test/sample.argb",
            timeout=self.cmd_timeout,
        )
        if not ok or rc != 0:
            return bool(self._fail(reasons, outcomes, case_name,
                                   f"missing app catalog test resources: {out}")[0])
        self._run_cmd_with_rc(
            f"rm -rf {home} {wm_probe} {shell_state} {sample_state} {wm_pid} {sock}; "
            f"rm -f /usr/share/applications/sample.app /usr/share/applications/icons/sample.argb; "
            f"mkdir {home} 2>/dev/null; mkdir {home}/.config 2>/dev/null; "
            f"mkdir /usr/share/applications/icons 2>/dev/null; "
            f"printf 'PinDesktop=sample\\n' > {home}/.config/applications.conf; true",
            timeout=self.cmd_timeout,
        )
        try:
            ok, rc, _ = self._run_cmd_with_rc(
                f"HOME={home} /bin/wm --socket {sock} --probe {nonce} "
                f"--shell /bin/shell_probe & printf '%s\\n' \"$!\" > {wm_pid}",
                timeout=self.cmd_timeout,
            )
            if not ok or rc != 0:
                return bool(self._fail(reasons, outcomes, case_name,
                                       "failed to start WM with shell_probe")[0])
            kv = self._wait_kv(wm_probe, lambda d: d.get("ready") == "1",
                               timeout=TAKEOVER_TIMEOUT_SECONDS)
            if not kv or kv.get("ready") != "1":
                return bool(self._fail(reasons, outcomes, case_name,
                                       f"new WM probe never ready: {kv}")[0])
            kv = self._wait_kv(
                shell_state,
                lambda d: d.get("connected") == "1" and d.get("privileged") == "1",
                timeout=TAKEOVER_TIMEOUT_SECONDS,
            )
            if not kv or kv.get("connected") != "1" or kv.get("privileged") != "1":
                return bool(self._fail(reasons, outcomes, case_name,
                                       f"shell_probe state not connected: {kv}")[0])

            # 1. Super+Space Launcher; search "uniqueprobe" -> 0 results before install.
            self._tap_combo_key("meta_l", "spc")
            kv = self._wait_kv(shell_state, lambda d: d.get("active_overlay") == "1",
                               timeout=10.0)
            if not kv or kv.get("active_overlay") != "1":
                return bool(self._fail(reasons, outcomes, case_name,
                                       f"Super+Space did not open Launcher: {kv}")[0])
            wkv = self._wait_kv(
                wm_probe,
                lambda d: any(w.get("title") == "wm_shell.launcher"
                              for w in self._get_windows(d, include_passive=True)),
                timeout=10.0,
            ) or {}
            if not any(w.get("title") == "wm_shell.launcher"
                       for w in self._get_windows(wkv, include_passive=True)):
                return bool(self._fail(reasons, outcomes, case_name,
                                       f"Launcher overlay window was not mapped: wins={self._get_windows(wkv, include_passive=True)} focused={wkv.get('focused')}")[0])
            time.sleep(0.3)
            for ch in "uniqueprobe":
                self._tap_key(ch)
            kv = self._wait_kv(
                shell_state,
                lambda d: d.get("launcher_count") == "0"
                and d.get("launcher_first_id", "") == "",
                timeout=10.0,
            )
            if not kv or kv.get("launcher_count") != "0":
                return bool(self._fail(reasons, outcomes, case_name,
                                       f"uninstalled search did not yield 0 results: {kv}")[0])
            self._tap_key("esc")
            time.sleep(0.1)
            self._tap_key("esc")
            kv = self._wait_kv(shell_state, lambda d: d.get("active_overlay") == "0",
                               timeout=10.0)
            if not kv or kv.get("active_overlay") != "0":
                return bool(self._fail(reasons, outcomes, case_name,
                                       f"Esc did not close Launcher: {kv}")[0])

            # 2. Copy sample resources into the catalog, reopen and search.
            ok, rc, out = self._run_cmd_with_rc(
                "mkdir /usr/share/applications/icons 2>/dev/null; "
                "cp /opt/test/sample.app /usr/share/applications/sample.app && "
                "cp /opt/test/sample.argb /usr/share/applications/icons/sample.argb",
                timeout=self.cmd_timeout,
            )
            if not ok or rc != 0:
                return bool(self._fail(reasons, outcomes, case_name,
                                       f"failed to copy sample resources: {out}")[0])
            self._tap_combo_key("meta_l", "spc")
            kv = self._wait_kv(shell_state, lambda d: d.get("active_overlay") == "1",
                               timeout=10.0)
            if not kv or kv.get("active_overlay") != "1":
                return bool(self._fail(reasons, outcomes, case_name,
                                       f"Launcher did not reopen: {kv}")[0])
            self._wait_kv(
                wm_probe,
                lambda d: any(w.get("title") == "wm_shell.launcher"
                              for w in self._get_windows(d, include_passive=True)),
                timeout=10.0,
            )
            time.sleep(0.3)
            for ch in "uniqueprobe":
                self._tap_key(ch)
            kv = self._wait_kv(
                shell_state,
                lambda d: d.get("launcher_count") == "1"
                and d.get("launcher_first_id") == "sample",
                timeout=10.0,
            )
            if not kv or kv.get("launcher_count") != "1" or kv.get("launcher_first_id") != "sample":
                return bool(self._fail(reasons, outcomes, case_name,
                                       f"installed search did not yield sample: {kv}")[0])

            # Verify the custom ARGB icon center pixel is magenta in a screenshot.
            wkv = self._wait_kv(
                wm_probe,
                lambda d: any(w.get("title") == "wm_shell.launcher"
                              for w in self._get_windows(d, include_passive=True)),
                timeout=10.0,
            )
            if not wkv:
                return bool(self._fail(reasons, outcomes, case_name,
                                       "Launcher window missing from WM probe")[0])
            launcher_win = next(w for w in self._get_windows(wkv, include_passive=True)
                                if w.get("title") == "wm_shell.launcher")
            fw = int(launcher_win.get("fw", 420))
            fx = int(launcher_win.get("fx", 0))
            fy = int(launcher_win.get("fy", 0))
            pad = 16
            isz = 28
            cell_w = fw - 2 * pad
            ix = fx + pad + (cell_w - isz) // 2 + isz // 2
            iy = fy + 84 + 12 + isz // 2
            icon_ok = False
            shot = None
            for _ in range(20):
                shot = self._screendump("08_catalog_search", reasons)
                if shot is not None:
                    r, g, b = shot.pixel(ix, iy)
                    if r > 200 and g < 80 and b > 200:
                        icon_ok = True
                        break
                time.sleep(0.25)
            if not icon_ok:
                px = shot.pixel(ix, iy) if shot is not None else None
                return bool(self._fail(reasons, outcomes, case_name,
                                       f"custom ARGB icon center not magenta at ({ix},{iy}): {px}")[0])

            # 3. Enter launches sample with Arg="two words" and isolated child state.
            self._tap_key("ret")
            kv = self._wait_kv(sample_state, lambda d: d.get("ready") == "1",
                               timeout=15.0)
            if not kv or kv.get("ready") != "1":
                return bool(self._fail(reasons, outcomes, case_name,
                                       f"sample probe did not become ready: {kv}")[0])
            if kv.get("argc") != "2" or kv.get("argv1") != "two words":
                return bool(self._fail(reasons, outcomes, case_name,
                                       f"sample argv mismatch: {kv}")[0])
            if kv.get("theme_seed") != "sage" or kv.get("theme_dark") != "0":
                return bool(self._fail(reasons, outcomes, case_name,
                                       f"sample theme env mismatch: {kv}")[0])
            if kv.get("wm_shell_fd_env") != "unset" or kv.get("fd_leak") != "0":
                return bool(self._fail(reasons, outcomes, case_name,
                                       f"sample inherited privileged fd/env: {kv}")[0])
            if kv.get("app_id_error") != "0":
                return bool(self._fail(reasons, outcomes, case_name,
                                       f"sample app id declaration failed: {kv}")[0])

            kv = self._wait_kv(shell_state, lambda d: d.get("win_count") == "2",
                               timeout=10.0)
            if not kv or kv.get("win_count") != "2":
                return bool(self._fail(reasons, outcomes, case_name,
                                       f"sample windows not registered: {kv}")[0])
            wkv = self._wait_kv(
                wm_probe,
                lambda d: sum(1 for w in self._get_windows(d, include_passive=True)
                              if w.get("title") in ("sh", "other")) >= 2,
                timeout=10.0,
            )
            wins = self._get_windows(wkv or {}, include_passive=True)
            by_title = {w.get("title"): w for w in wins}
            if "sh" not in by_title or "other" not in by_title:
                return bool(self._fail(reasons, outcomes, case_name,
                                       f"sample windows missing titles: {wins}")[0])

            # 4. Click pinned Dock entry -> MRU activation, no new window.
            dock = by_title.get("wm_shell.dock")
            if not dock:
                return bool(self._fail(reasons, outcomes, case_name,
                                       f"dock missing from WM probe: {wins}")[0])
            dock_x = int(dock.get("fx", 0)) + 76
            dock_y = int(dock.get("fy", 0)) + 27
            prev_focus = int(kv.get("focused_handle", "0"))
            self._click(wm_probe, dock_x, dock_y)
            other_id = str(by_title["other"]["id"])
            wk_after = self._wait_kv(
                wm_probe,
                lambda d: int(d.get("focused", "0")) == int(other_id),
                timeout=5.0,
            ) or {}
            skv = self._wait_kv(
                shell_state,
                lambda d: d.get("win_count") == "2"
                and d.get("focused_handle") == other_id,
                timeout=5.0,
            ) or {}
            if skv.get("win_count") != "2":
                return bool(self._fail(reasons, outcomes, case_name,
                                       f"pinned click changed window count: {skv}")[0])
            if int(wk_after.get("focused", "0")) != int(other_id):
                return bool(self._fail(reasons, outcomes, case_name,
                                       f"pinned click did not keep MRU focus: wm={wk_after} shell={skv} prev={prev_focus}")[0])
            if skv.get("focused_handle") != other_id:
                return bool(self._fail(reasons, outcomes, case_name,
                                       f"shell focused_handle mismatch after pinned click: {skv} wm_focused={wk_after.get('focused')} prev={prev_focus}")[0])

            # 5. Remove resources -> search 0; old windows remain in Overview.
            ok, rc, out = self._run_cmd_with_rc(
                "rm -f /usr/share/applications/sample.app "
                "/usr/share/applications/icons/sample.argb; true",
                timeout=self.cmd_timeout,
            )
            if not ok or rc != 0:
                return bool(self._fail(reasons, outcomes, case_name,
                                       f"failed to remove sample resources: {out}")[0])
            self._tap_combo_key("meta_l", "spc")
            self._wait_kv(shell_state, lambda d: d.get("active_overlay") == "1", timeout=10.0)
            self._wait_kv(
                wm_probe,
                lambda d: any(w.get("title") == "wm_shell.launcher"
                              for w in self._get_windows(d, include_passive=True)),
                timeout=10.0,
            )
            time.sleep(0.3)
            for ch in "uniqueprobe":
                self._tap_key(ch)
            kv = self._wait_kv(
                shell_state,
                lambda d: d.get("launcher_count") == "0"
                and d.get("launcher_first_id", "") == "",
                timeout=10.0,
            )
            if not kv or kv.get("launcher_count") != "0":
                return bool(self._fail(reasons, outcomes, case_name,
                                       f"post-remove search still matches: {kv}")[0])
            self._tap_key("esc")
            time.sleep(0.1)
            self._tap_key("esc")
            self._wait_kv(shell_state, lambda d: d.get("active_overlay") == "0", timeout=10.0)

            self._tap_combo_key("meta_l", "tab")
            kv = self._wait_kv(shell_state, lambda d: d.get("active_overlay") == "2",
                               timeout=10.0)
            if not kv or kv.get("active_overlay") != "2":
                return bool(self._fail(reasons, outcomes, case_name,
                                       f"Super+Tab did not open Overview: {kv}")[0])
            wkv = self._wait_kv(wm_probe, lambda d: d.get("ready") == "1", timeout=5.0) or {}
            wins = self._get_windows(wkv, include_passive=True)
            titles = {w.get("title") for w in wins}
            if "sh" not in titles or "other" not in titles:
                return bool(self._fail(reasons, outcomes, case_name,
                                       f"removed app windows lost from Overview: {wins}")[0])
            self._tap_key("esc")
            self._pass(outcomes, case_name,
                       "install/search/icon/launch/pinned/overview verified")
            return True
        finally:
            self._catalog_cleanup(home, wm_pid, sock, wm_probe)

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
                f"/bin/wm_shell --socket {sock} --wallpaper /tmp/gd_wp.ppm "
                f"--wallpaper-mode stretch & printf '%s\\n' \"$!\" > {shpid}",
                timeout=self.cmd_timeout,
            )
            kv = self._wait_kv(
                probe,
                lambda d: int(d.get("wallpaper", "0")) == 1
                and int(d.get("windows", "0")) >= 3
                and int(d.get("work_top", "0")) == 0
                and int(d.get("work_bottom", "0")) == 62,
                timeout=TAKEOVER_TIMEOUT_SECONDS,
            )
            if not kv or kv.get("work_top") != "0" or kv.get("work_bottom") != "62":
                return self._fail(reasons, outcomes, "desktop_start",
                                  f"shell panels/wallpaper not mapped: {kv}")
            wins = self._get_windows(kv, include_passive=True)
            by_title = {w.get("title"): w for w in wins}
            dock = by_title.get("wm_shell.dock")
            pill = by_title.get("wm_shell.status_pill")
            if not dock or dock.get("layer") != 2 or dock.get("zone") != 62:
                return self._fail(reasons, outcomes, "desktop_start",
                                  f"bad wm_shell.dock window: {dock} ({wins})")
            if not pill or pill.get("layer") != 2 or pill.get("zone") != 0:
                return self._fail(reasons, outcomes, "desktop_start",
                                  f"bad wm_shell.status_pill window: {pill} ({wins})")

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

            # ── Dock 焦点与统一 Launcher 浮层开合 ──
            case_name = "desktop_keyboard_navigation"
            self.log(f"  [gui-desktop smp={self.smp}] starting {case_name}")
            time.sleep(SETTLE_SECONDS)
            # Click left-most Launcher icon on floating dock (inside input_rect).
            dock_x = int(dock.get("fx", home.width // 2 - 180)) + 24
            dock_y = int(dock.get("fy", home.height - 62)) + 24
            self._click(probe, dock_x, dock_y)
            kv = self._wait_kv(
                probe,
                lambda d: any("wm_shell.launcher" in str(w.get("title", ""))
                              for w in self._get_windows(d, include_passive=True)),
                timeout=10.0,
            )
            if not kv or not any("wm_shell.launcher" in str(w.get("title", ""))
                                 for w in self._get_windows(kv, include_passive=True)):
                return self._fail(reasons, outcomes, case_name,
                                  f"clicking Dock Launcher did not open wm_shell.launcher: {kv}")
            launcher = self._screendump("03_launcher", reasons)
            if launcher is None or surface_diff(home, launcher) < MIN_SURFACE_DIFF:
                return self._fail(reasons, outcomes, case_name,
                                  "screen did not change when wm_shell.launcher opened")

            # Esc -> dismiss Launcher overlay back to 3 base windows.
            self._tap_key("esc")
            kv = self._wait_kv(
                probe,
                lambda d: int(d.get("windows", "0")) == 3
                and not any("wm_shell.launcher" in str(w.get("title", ""))
                            for w in self._get_windows(d, include_passive=True)),
                timeout=10.0,
            )
            if not kv or int(kv.get("windows", "0")) != 3:
                return self._fail(reasons, outcomes, case_name,
                                  f"Esc did not close wm_shell.launcher: {kv}")

            # Click Status Pill -> open Control Center overlay, Esc to dismiss.
            pill_x = int(pill.get("fx", home.width - 80)) + int(pill.get("fw", 100)) // 2
            pill_y = int(pill.get("fy", home.height - 44)) + int(pill.get("fh", 44)) // 2
            self._click(probe, pill_x, pill_y)
            kv = self._wait_kv(
                probe,
                lambda d: any("wm_shell.control" in str(w.get("title", ""))
                              for w in self._get_windows(d, include_passive=True)),
                timeout=10.0,
            )
            if not kv or not any("wm_shell.control" in str(w.get("title", ""))
                                 for w in self._get_windows(kv, include_passive=True)):
                return self._fail(reasons, outcomes, case_name,
                                  f"clicking Status Pill did not open wm_shell.control: {kv}")
            control = self._screendump("04_control_center", reasons)
            if control is None or surface_diff(home, control) < 0.005:
                return self._fail(reasons, outcomes, case_name,
                                  "screen did not change when wm_shell.control opened")
            self._tap_key("esc")
            kv = self._wait_kv(
                probe,
                lambda d: int(d.get("windows", "0")) == 3,
                timeout=10.0,
            )
            if not kv or int(kv.get("windows", "0")) != 3:
                return self._fail(reasons, outcomes, case_name,
                                  f"Esc did not close wm_shell.control: {kv}")
            if not self._observe_check_panic(case_name, reasons):
                return self._fail(reasons, outcomes, case_name,
                                  reasons[-1] if reasons else "panic")
            self._pass(outcomes, case_name)

            # ── GUI-7D: 启动迁移至 libui.so 的 Settings / Packages 并截图核验 ──
            case_name = "desktop_libui_apps"
            self.log(f"  [gui-desktop smp={self.smp}] starting {case_name}")
            set_probe = "/tmp/gd_set.probe"
            set_pid = "/tmp/gd_set.pid"
            pkg_probe = "/tmp/gd_pkg.probe"
            pkg_pid = "/tmp/gd_pkg.pid"
            self._run_cmd_with_rc(
                f"rm -f {set_probe} {set_pid} {pkg_probe} {pkg_pid}",
                timeout=self.cmd_timeout,
            )

            # 1. /bin/settings
            ok, rc, out = self._run_cmd_with_rc(
                f"/bin/settings --socket {sock} --probe {set_probe} & "
                f"printf '%s\\n' \"$!\" > {set_pid}",
                timeout=self.cmd_timeout,
            )
            if not ok or rc != 0:
                return self._fail(reasons, outcomes, case_name,
                                  f"failed to start /bin/settings: {out}")
            kv_set = self._wait_kv(
                set_probe,
                lambda d: "section" in d and "scale_pct" in d,
                timeout=15.0,
            )
            if not kv_set:
                return self._fail(reasons, outcomes, case_name,
                                  "settings probe did not appear or was incomplete")
            kv_wm = self._wait_kv(
                probe,
                lambda d: any("settings" in str(w.get("title", "")).lower()
                              for w in self._get_windows(d, include_passive=True)),
                timeout=10.0,
            )
            if not kv_wm:
                return self._fail(reasons, outcomes, case_name,
                                  f"Settings window did not register with wm: {kv_wm}")
            shot_set = self._screendump("05_settings", reasons)
            if shot_set is None or surface_diff(home, shot_set) < MIN_SURFACE_DIFF:
                return self._fail(reasons, outcomes, case_name,
                                  "screen did not change when /bin/settings opened")
            self._run_cmd_with_rc(
                f"kill $(cat {set_pid} 2>/dev/null) 2>/dev/null; true",
                timeout=self.cmd_timeout,
            )
            self._wait_kv(
                probe,
                lambda d: not any("settings" in str(w.get("title", "")).lower()
                                  for w in self._get_windows(d, include_passive=True)),
                timeout=10.0,
            )

            # 2. /bin/packages
            ok, rc, out = self._run_cmd_with_rc(
                f"/bin/packages --socket {sock} --probe {pkg_probe} & "
                f"printf '%s\\n' \"$!\" > {pkg_pid}",
                timeout=self.cmd_timeout,
            )
            if not ok or rc != 0:
                return self._fail(reasons, outcomes, case_name,
                                  f"failed to start /bin/packages: {out}")
            kv_pkg = self._wait_kv(
                pkg_probe,
                lambda d: d.get("ready") == "1" and d.get("app") == "packages",
                timeout=15.0,
            )
            if not kv_pkg:
                return self._fail(reasons, outcomes, case_name,
                                  "packages probe did not appear or was incomplete")
            kv_wm = self._wait_kv(
                probe,
                lambda d: any("package" in str(w.get("title", "")).lower()
                              for w in self._get_windows(d, include_passive=True)),
                timeout=10.0,
            )
            if not kv_wm:
                return self._fail(reasons, outcomes, case_name,
                                  f"Packages window did not register with wm: {kv_wm}")
            shot_pkg = self._screendump("06_packages", reasons)
            if shot_pkg is None or surface_diff(home, shot_pkg) < MIN_SURFACE_DIFF:
                return self._fail(reasons, outcomes, case_name,
                                  "screen did not change when /bin/packages opened")
            self._run_cmd_with_rc(
                f"kill $(cat {pkg_pid} 2>/dev/null) 2>/dev/null; true",
                timeout=self.cmd_timeout,
            )
            self._wait_kv(
                probe,
                lambda d: not any("package" in str(w.get("title", "")).lower()
                                  for w in self._get_windows(d, include_passive=True)),
                timeout=10.0,
            )
            # 3. /bin/files
            files_probe = "/tmp/gd_files.probe"
            files_pid = "/tmp/gd_files.pid"
            self._run_cmd_with_rc(
                f"rm -f {files_probe} {files_pid}",
                timeout=self.cmd_timeout,
            )
            ok, rc, out = self._run_cmd_with_rc(
                f"/bin/files --socket {sock} --probe {files_probe} / & "
                f"printf '%s\\n' \"$!\" > {files_pid}",
                timeout=self.cmd_timeout,
            )
            if not ok or rc != 0:
                return self._fail(reasons, outcomes, case_name,
                                  f"failed to start /bin/files: {out}")
            kv_files = self._wait_kv(
                files_probe,
                lambda d: d.get("ready") == "1" and "cwd" in d,
                timeout=15.0,
            )
            if not kv_files:
                return self._fail(reasons, outcomes, case_name,
                                  "files probe did not appear or was incomplete")
            kv_wm = self._wait_kv(
                probe,
                lambda d: any("files" in str(w.get("title", "")).lower()
                              for w in self._get_windows(d, include_passive=True)),
                timeout=10.0,
            )
            if not kv_wm:
                return self._fail(reasons, outcomes, case_name,
                                  f"Files window did not register with wm: {kv_wm}")
            shot_files = self._screendump("07_files", reasons)
            if shot_files is None or surface_diff(home, shot_files) < MIN_SURFACE_DIFF:
                return self._fail(reasons, outcomes, case_name,
                                  "screen did not change when /bin/files opened")
            self._run_cmd_with_rc(
                f"kill $(cat {files_pid} 2>/dev/null) 2>/dev/null; true",
                timeout=self.cmd_timeout,
            )
            self._wait_kv(
                probe,
                lambda d: not any("files" in str(w.get("title", "")).lower()
                                  for w in self._get_windows(d, include_passive=True)),
                timeout=10.0,
            )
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
            if not self._run_catalog_scenario(reasons, outcomes):
                return False, reasons, outcomes
            return True, reasons, outcomes
        finally:
            self._run_cmd_with_rc(
                f"kill $(cat {shpid} {wmpid} /tmp/gd_set.pid /tmp/gd_pkg.pid /tmp/gd_files.pid 2>/dev/null) 2>/dev/null; "
                f"sleep 1; rm -f {probe} {sock} {wmpid} {shpid} "
                f"/tmp/gd_set.probe /tmp/gd_set.pid /tmp/gd_pkg.probe /tmp/gd_pkg.pid "
                f"/tmp/gd_files.probe /tmp/gd_files.pid /tmp/gd_wp.ppm",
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
