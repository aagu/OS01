#!/usr/bin/env python3
"""OS01 GUI-5c Window Server + 合成器 (user/wm) QEMU 端到端门禁。

覆盖规格 §9 与实施计划 Commit 6 的 7 个真机端到端验证步骤（SMP=1 与 SMP=2）：
1. 启动 /bin/wm 独占显示，运行 wm_demo --probe-bypass 验证 /dev/fb 与 /dev/gfx0 旁路均返回 EACCES。
2. 同时启动 3 个独立客户端进程（wm_demo、wm_gui_app、第二个 wm_demo），验证多窗口重叠渲染。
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
import subprocess
import sys
import tempfile
import time
import uuid
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Callable, Dict, List, Optional, Tuple

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from qemutests.boot_suite import write_suite_report  # noqa: E402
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
from qemutests.event_trace import (  # noqa: E402
    ALL_EVENT_IDS,
    TraceCaptureError,
    capture,
    check_futex,
    check_tlb,
    check_wm,
    cpu_ids,
    event_ids,
    run_absent,
    run_access,
    run_futex,
    tlb_messages,
)

CORE_MATRIX = (1, 2)
KEY_PACE_SECONDS = 0.05
MOUSE_PACE_SECONDS = 0.03
MOUSE_STEP_MAX = 48
STARTUP_TIMEOUT_SECONDS = 20.0
MIN_DISTINCT_COLORS = 5
MIN_SURFACE_DIFF = 0.01
# --event-trace WM capture: the WM renders on demand and every CPU keeps
# only its last 256 records, so a capture that shows no present is followed
# by a real one (a pointer move) and taken again.
TRACE_WM_ATTEMPTS = 3
TRACE_WM_MOVE = 24
TRACE_WM_SETTLE_SECONDS = 0.4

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
            if k in ("id", "mapped", "fx", "fy", "fw", "fh", "cx", "cy", "cw", "ch",
                     "layer", "zone", "passive", "pid"):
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
    def _is_close_button(px: int, py: int) -> bool:
        # SSD close button: 20x18 at (fx+fw-25, fy+3); clicking it closes the window.
        return (target["fx"] + target["fw"] - 25 <= px < target["fx"] + target["fw"] - 5
                and target["fy"] + 3 <= py < target["fy"] + 21)

    for px, py in candidates:
        if (_rect_contains(target, px, py) and not _is_close_button(px, py)
                and not any(_rect_contains(u, px, py) for u in upper)):
            return px, py
    for py in range(target["fy"] + 6, target["fy"] + target["fh"] - 4, 12):
        for px in range(target["fx"] + 6, target["fx"] + target["fw"] - 4, 12):
            if not _is_close_button(px, py) and not any(_rect_contains(u, px, py) for u in upper):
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
        arch: str = "x86_64",
        qemu_bin: Optional[str] = None,
        event_trace: bool = False,
        trace_smoke: Optional[str] = None,
    ):
        if arch not in ("x86_64", "aarch64"):
            raise ValueError(f"unsupported arch: {arch!r}")
        if trace_smoke not in (None, "disabled", "single"):
            raise ValueError(f"unsupported trace smoke mode: {trace_smoke!r}")
        self.smp = smp
        self.image = image
        self.firmware = firmware
        self.arch = arch
        self.qemu_bin = qemu_bin
        self.log = log
        self.session_factory = session_factory
        self.qmp_factory = qmp_factory
        self.run_dir = run_dir or Path(tempfile.mkdtemp(prefix=f"os01-wm-{arch}-smp{smp}-"))
        self.timeout = timeout if timeout is not None else 240.0
        self.boot_timeout = min(self.timeout, 45.0 if arch == "aarch64" else 30.0)
        self.cmd_timeout = min(self.timeout, 20.0 if arch == "aarch64" else 15.0)
        self.qmp: Optional[Any] = None
        self.session: Optional[Any] = None
        self.event_trace = event_trace
        self.trace_smoke = trace_smoke
        self._trace_snapshots: List[dict] = []

    def _serial_text(self) -> str:
        if isinstance(self.session, MachineSession):
            if self.session.serial_log.is_file():
                return self.session.serial_log.read_text(encoding="utf-8", errors="replace")
            return ""
        return getattr(self.session, "text", "")

    def _run_cmd_with_rc(self, cmd: str, timeout: float = 10.0) -> Tuple[bool, int, str]:
        try:
            rc, out = self.session.exec_cmd(cmd, timeout=timeout)
            return True, rc, out
        except TimeoutError:
            return False, -1, ""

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

    def _get_wm_windows(self, wm_kv: Dict[str, str], include_passive: bool = False) -> List[Dict[str, Any]]:
        count = int(wm_kv.get("windows", "0"))
        wins: List[Dict[str, Any]] = []
        for i in range(count):
            raw = wm_kv.get(f"win_{i}")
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

    def _screendump_until_change(
        self,
        label: str,
        baseline: Surface,
        min_diff: float,
        reasons: Optional[List[str]] = None,
        timeout: float = 2.0,
    ) -> Optional[Surface]:
        """Poll screendump until the compositor presents a changed frame.

        WM probe state is written at the end of the event-loop iteration that
        processed input, while presentation can be deferred to the 16 ms frame
        timer.  A single immediate screendump can therefore race the pending
        frame and capture the pre-event image.
        """
        deadline = time.monotonic() + timeout
        shot: Optional[Surface] = None
        while True:
            shot = self._screendump(label, reasons)
            if shot is None:
                return None
            if surface_diff(baseline, shot) >= min_diff:
                return shot
            if time.monotonic() >= deadline:
                return shot
            time.sleep(0.04)

    def _observe_check_panic(self, label: str, reasons: List[str]) -> bool:
        time.sleep(0.2)
        if _panic_in(self._serial_text()):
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
            text = self._serial_text()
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

    # ── event tracing (OSREF-5 ①) ──
    # qemutests/event_trace.py raises TraceCaptureError with the reason; a
    # case either passes whole or fails through _fail, and every snapshot
    # it took stays in run_dir.  A missing TLB record cannot be produced
    # again (the probe runs once at boot: that takes a new VM); any other
    # missing record takes the workload that produces it to run again.

    def _trace_capture(self, label: str) -> dict:
        snap = capture(self.session, self.run_dir, label)
        self._trace_snapshots.append(snap)
        self.log(
            f"  [wm smp={self.smp}] event trace {label}: {snap['bytes']} bytes "
            f"in {snap['chunks']} chunk(s) -> {snap['path']}"
        )
        return snap

    def _trace_case(
        self,
        reasons: List[str],
        outcomes: List[dict],
        case_name: str,
        steps: Callable[[], None],
    ) -> Optional[Tuple[bool, List[str], List[dict]]]:
        self.log(f"  [wm smp={self.smp}] {case_name}")
        try:
            steps()
        except TraceCaptureError as exc:
            return self._fail(reasons, outcomes, case_name, f"event trace check failed: {exc}")
        outcomes.append({"smp": self.smp, "case": case_name, "status": "PASS"})
        return None

    def _run_trace_smoke(
        self, reasons: List[str], outcomes: List[dict]
    ) -> Tuple[bool, List[str], List[dict]]:
        """--trace-smoke on one CPU: the only case of the run."""

        def steps() -> None:
            if self.trace_smoke == "disabled":
                run_absent(self.session, "disabled")
                return
            run_access(self.session, "access")
            snap = self._trace_capture("single")
            cpus = cpu_ids(snap["trace"])
            if cpus != {0}:
                raise TraceCaptureError(f"the one-CPU snapshot covers CPUs {sorted(cpus)}")
            messages = tlb_messages(self.session)
            if messages:
                raise TraceCaptureError(f"{len(messages)} event_trace_tlb message(s) on one CPU")

        failure = self._trace_case(reasons, outcomes, f"trace_smoke_{self.trace_smoke}", steps)
        if failure:
            return failure
        return True, reasons, outcomes

    def _run_trace_boot_checks(
        self, reasons: List[str], outcomes: List[dict]
    ) -> Optional[Tuple[bool, List[str], List[dict]]]:
        """--event-trace, straight after the handshake.  The TLB shootdown
        goes first: its completion is the oldest record in CPU 1's ring and
        the periodic tick keeps overwriting the window."""
        if self.smp < 2:
            return self._fail(
                reasons, outcomes, "event_trace_tlb",
                "--event-trace needs a two-CPU guest (--cpus 2): the shootdown completes on CPU 1",
            )

        def tlb_steps() -> None:
            snap = self._trace_capture("tlb")
            info = check_tlb(snap["trace"], tlb_messages(self.session), arch=self.arch)
            self.log(
                f"  [wm smp={self.smp}] event trace tlb: cpu={info['cpu']} "
                f"gen={info['gen']} at {info['timestamp']} ns"
            )

        failure = self._trace_case(reasons, outcomes, "event_trace_tlb", tlb_steps)
        if failure:
            return failure

        def syscall_steps() -> None:
            run_access(self.session, "access")
            wait_tid, wake_tid = run_futex(self.session, "futex")
            snap = self._trace_capture("futex")
            check_futex(snap["trace"], wait_tid, wake_tid)

        return self._trace_case(reasons, outcomes, "event_trace_syscalls", syscall_steps)

    def _trace_wm_steps(self) -> None:
        ok, rc, out = self._run_cmd_with_rc("cat /tmp/wm.pid", timeout=self.cmd_timeout)
        words = out.split()
        pid_text = words[-1] if words else ""
        if not ok or rc != 0 or not pid_text.isdigit():
            raise TraceCaptureError(
                f"cannot read the WM pid from /tmp/wm.pid (ok={ok} rc={rc} out={out!r})")
        pid = int(pid_text)

        snap: dict = {}
        last: Optional[TraceCaptureError] = None
        for attempt in range(TRACE_WM_ATTEMPTS):
            if attempt:
                self._move_rel(TRACE_WM_MOVE, TRACE_WM_MOVE)
                time.sleep(TRACE_WM_SETTLE_SECONDS)
            snap = self._trace_capture("wm" if attempt == 0 else f"wm-retry{attempt}")
            try:
                check_wm(snap["trace"], pid)
            except TraceCaptureError as exc:
                last = exc
                continue
            last = None
            break
        if last is not None:
            raise last

        # Taken together, the run's snapshots carry the whole event
        # dictionary, and the WM one both CPUs.
        ids: set = set()
        for taken in self._trace_snapshots:
            ids |= event_ids(taken["trace"])
        missing = sorted(ALL_EVENT_IDS - ids)
        if missing:
            raise TraceCaptureError(f"the captures lack event ids {missing}")
        cpus = cpu_ids(snap["trace"])
        if cpus != set(range(self.smp)):
            raise TraceCaptureError(
                f"the WM snapshot covers CPUs {sorted(cpus)}, expected {list(range(self.smp))}")

    def run_all(self) -> Tuple[bool, List[str], List[dict]]:
        reasons: List[str] = []
        outcomes: List[dict] = []
        self.run_dir.mkdir(parents=True, exist_ok=True)
        try:
            if self.session_factory:
                qmp_sock = f"/tmp/os01-wm-smp{self.smp}-{uuid.uuid4().hex[:8]}.sock"
                argv = _qemu_argv(str(self.image), str(self.firmware), qmp_sock, smp=self.smp)
                self.session = self.session_factory(argv, self.run_dir, self.timeout, writable_stdin=True)
                self.session.start()
                self.qmp = self.qmp_factory(qmp_sock) if self.qmp_factory else QmpClient(qmp_sock, timeout=15.0)
                self.qmp.connect()
            else:
                if self.arch == "aarch64":
                    profile = MachineProfile(
                        arch="aarch64",
                        firmware=str(self.firmware),
                        image=str(self.image),
                        cpus=self.smp,
                        memory="512",
                        snapshot=False,
                        writable=True,
                        interactive=True,
                        pvpanic=True,
                        modern_virtio_mmio=True,
                        usb_input="direct",
                        qemu_bin=self.qemu_bin,
                        extra_qemu_args=[
                            "-device", "bochs-display",
                            "-netdev", "user,id=net0,dhcpstart=10.0.2.20",
                            "-device", "virtio-net-device,netdev=net0",
                        ],
                    )
                else:
                    profile = MachineProfile(
                        arch="x86_64",
                        firmware=str(self.firmware),
                        image=str(self.image),
                        cpus=self.smp,
                        memory="512",
                        snapshot=False,
                        writable=True,
                        interactive=True,
                        pvpanic=True,
                        qemu_bin=self.qemu_bin,
                        extra_qemu_args=[
                            "-accel", "tcg",
                            "-netdev", "user,id=net0,dhcpstart=10.0.2.20",
                            "-device", "e1000,netdev=net0",
                        ],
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
                    reasons.append(f"QMP transcript failed: {exc}")
                    return False, reasons, outcomes

            # ── 0. Boot & handshake ──
            case_name = "boot/handshake"
            self.log(f"  [wm smp={self.smp}] {case_name}")
            try:
                self.session.wait_ready(timeout=self.boot_timeout)
            except TimeoutError as exc:
                return self._fail(reasons, outcomes, case_name, f"boot/testd handshake failed: {exc}")
            terminal_shot = self._screendump("01_terminal", reasons)
            if terminal_shot is None:
                return self._fail(reasons, outcomes, case_name, "initial screendump failed")
            outcomes.append({"smp": self.smp, "case": case_name, "status": "PASS"})

            # ── 0t. Event tracing: --trace-smoke is the whole run; --event-trace
            # takes the boot-time TLB shootdown before anything else runs ──
            if self.trace_smoke is not None:
                return self._run_trace_smoke(reasons, outcomes)
            if self.event_trace:
                failure = self._run_trace_boot_checks(reasons, outcomes)
                if failure:
                    return failure

            # ── 0a. WM control node lifecycle & real syscall checks ──
            case_name = "wm_control_lifecycle"
            self.log(f"  [wm smp={self.smp}] {case_name}")
            ok_abs, rc_abs, out_abs = self._run_cmd_with_rc(
                "/bin/test_wm_control absent", timeout=self.cmd_timeout
            )
            if not ok_abs or rc_abs != 0:
                return self._fail(
                    reasons, outcomes, case_name,
                    f"absent check failed (ok={ok_abs} rc={rc_abs} out={out_abs!r})",
                )
            ctl_nonce = f"ctl{self.smp}_{int(time.time())}"
            ctl_sock = f"/tmp/wm-ctl-{ctl_nonce}.sock"
            ctl_probe = f"/tmp/wm-probe-{ctl_nonce}.state"
            ok_s, rc_s, _ = self._run_cmd_with_rc(
                f"/bin/wm --socket {ctl_sock} --probe {ctl_nonce} & printf '%s\\n' \"$!\" > /tmp/wm_ctl.pid",
                timeout=self.cmd_timeout,
            )
            if not ok_s or rc_s != 0:
                return self._fail(reasons, outcomes, case_name, "failed to start WM for control lifecycle")
            ctl_kv = self._wait_kv(ctl_probe, lambda d: d.get("ready") == "1", timeout=STARTUP_TIMEOUT_SECONDS)
            if not ctl_kv:
                return self._fail(reasons, outcomes, case_name, "WM control lifecycle instance not ready")
            ok_fd, rc_fd, out_fd = self._run_cmd_with_rc(
                "/bin/test_wm_control fd", timeout=self.cmd_timeout
            )
            if not ok_fd or rc_fd != 0:
                self._run_cmd_with_rc("kill $(cat /tmp/wm_ctl.pid 2>/dev/null) 2>/dev/null; true", timeout=self.cmd_timeout)
                return self._fail(
                    reasons, outcomes, case_name,
                    f"fd syscall check failed (ok={ok_fd} rc={rc_fd} out={out_fd!r})",
                )
            self._run_cmd_with_rc(
                "rm -f /tmp/wmctl_ready /tmp/wmctl_go /tmp/wmctl_rst.out /tmp/wmctl_rst.rc; "
                "(/bin/test_wm_control restart /tmp/wmctl_ready /tmp/wmctl_go > /tmp/wmctl_rst.out 2>&1; "
                "echo $? > /tmp/wmctl_rst.rc) & "
                "printf '%s\\n' \"$!\" > /tmp/wmctl_rst.pid",
                timeout=self.cmd_timeout,
            )
            rst_ready = self._wait_kv("/tmp/wmctl_ready", lambda d: True, timeout=8.0)
            if rst_ready is None:
                self._run_cmd_with_rc("kill $(cat /tmp/wm_ctl.pid 2>/dev/null) $(cat /tmp/wmctl_rst.pid 2>/dev/null) 2>/dev/null; true", timeout=self.cmd_timeout)
                return self._fail(reasons, outcomes, case_name, "restart probe did not signal ready")
            self._run_cmd_with_rc("kill $(cat /tmp/wm_ctl.pid 2>/dev/null) 2>/dev/null; true", timeout=self.cmd_timeout)
            time.sleep(0.5)
            ctl_nonce2 = f"ctl2{self.smp}_{int(time.time())}"
            ctl_probe2 = f"/tmp/wm-probe-{ctl_nonce2}.state"
            self._run_cmd_with_rc(
                f"/bin/wm --socket {ctl_sock} --probe {ctl_nonce2} & printf '%s\\n' \"$!\" > /tmp/wm_ctl.pid",
                timeout=self.cmd_timeout,
            )
            ctl_kv2 = self._wait_kv(ctl_probe2, lambda d: d.get("ready") == "1", timeout=STARTUP_TIMEOUT_SECONDS)
            if not ctl_kv2:
                return self._fail(reasons, outcomes, case_name, "restarted WM did not become ready")
            self._run_cmd_with_rc("echo GO > /tmp/wmctl_go", timeout=self.cmd_timeout)
            self._wait_kv("/tmp/wmctl_rst.rc", lambda d: True, timeout=12.0)
            ok_rw, rc_rw, out_rw = self._run_cmd_with_rc(
                "rc=$(cat /tmp/wmctl_rst.rc 2>/dev/null || echo 1); cat /tmp/wmctl_rst.out; exit $rc",
                timeout=self.cmd_timeout,
            )
            self._run_cmd_with_rc(
                "kill $(cat /tmp/wm_ctl.pid 2>/dev/null) 2>/dev/null; "
                f"rm -f {ctl_sock} {ctl_probe} {ctl_probe2} /tmp/wm_ctl.pid /tmp/wmctl_ready /tmp/wmctl_go /tmp/wmctl_rst.pid /tmp/wmctl_rst.out /tmp/wmctl_rst.rc",
                timeout=self.cmd_timeout,
            )
            time.sleep(0.4)
            if not ok_rw or rc_rw != 0:
                return self._fail(
                    reasons, outcomes, case_name,
                    f"restart check failed (ok={ok_rw} rc={rc_rw} out={out_rw!r})",
                )
            outcomes.append({"smp": self.smp, "case": case_name, "status": "PASS"})

            # ── 0b. Layered surface stacking, work area, focus, and clipping ──
            case_name = "wm_layer_focus_and_clip"
            self.log(f"  [wm smp={self.smp}] {case_name}")
            ok_ly, _, ly_err = self._run_wm_layer_focus_and_clip(reasons)
            if not ok_ly:
                return self._fail(reasons, outcomes, case_name, ly_err)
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
                "/bin/wm_demo --title DemoB --color 0xAA6622 --width 240 --height 160 "
                "--probe /tmp/demo_b.state & printf '%s\\n' \"$!\" > /tmp/demo_b.pid",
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
            shot_three = self._screendump_until_change(
                "02_three_windows", terminal_shot, MIN_SURFACE_DIFF, reasons
            )
            if shot_three is None or is_fault_pure_color(shot_three):
                return self._fail(reasons, outcomes, case_name, "invalid screendump with 3 windows")
            if _distinct_colors(shot_three) < MIN_DISTINCT_COLORS:
                return self._fail(reasons, outcomes, case_name, "3-window screendump lacks distinct colors")
            if surface_diff(terminal_shot, shot_three) < MIN_SURFACE_DIFF:
                return self._fail(reasons, outcomes, case_name, "screen did not change after launching 3 windows")
            outcomes.append({"smp": self.smp, "case": case_name, "status": "PASS"})

            # ── 2t. Event tracing: the compositor's presents, with the WM up ──
            if self.event_trace:
                failure = self._trace_case(reasons, outcomes, "event_trace_wm", self._trace_wm_steps)
                if failure:
                    return failure

            # ── 3. Pointer click lower window -> Z-order raise & focus switch ──
            case_name = "wm_zorder_raise_and_focus"
            self.log(f"  [wm smp={self.smp}] {case_name}")
            wm_kv = self._read_kv_file(wm_probe, timeout=3.0) or wm_kv
            wins = self._get_wm_windows(wm_kv)

            def _point_is_exposed(win_list: List[Dict[str, Any]], idx: int, px: int, py: int) -> bool:
                target = win_list[idx]
                upper = win_list[idx + 1 :]
                if not _rect_contains(target, px, py):
                    return False
                if (target["fx"] + target["fw"] - 25 <= px < target["fx"] + target["fw"] - 5
                        and target["fy"] + 3 <= py < target["fy"] + 21):
                    return False
                return not any(_rect_contains(u, px, py) for u in upper)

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

            tx, ty = _find_exposed_point(wins, demo_idx)
            # If the top window (e.g. OS01 Window) completely covers DemoA,
            # drag the top window's titlebar rightwards to uncover DemoA first.
            if not _point_is_exposed(wins, demo_idx, tx, ty) and len(wins) >= 2:
                top_w = wins[-1]
                drag_x = top_w["fx"] + top_w["fw"] // 2
                drag_y = top_w["fy"] + 10
                self._move_pointer_to(wm_probe, drag_x, drag_y)
                self.qmp.input_events([qmp_btn_event(True, "left")])
                time.sleep(0.08)
                self._move_rel(340, 0)
                time.sleep(0.08)
                self.qmp.input_events([qmp_btn_event(False, "left")])
                wm_kv = self._wait_kv(
                    wm_probe,
                    lambda d: any(
                        w["id"] == top_w["id"] and w["fx"] > top_w["fx"] + 100
                        for w in self._get_wm_windows(d)
                    ),
                    timeout=5.0,
                ) or wm_kv
                wins = self._get_wm_windows(wm_kv)
                demo_idx = next((i for i, w in enumerate(wins) if w.get("title") == "DemoA"), 0)
                tx, ty = _find_exposed_point(wins, demo_idx)

            demo_id = wins[demo_idx]["id"]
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

            shot_raised = self._screendump_until_change(
                "03_raise_focus", shot_three, 0.002, reasons
            )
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
            self._move_pointer_to(wm_probe, orig_fx + top_win["fw"] // 2, orig_fy + 21)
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

            shot_resized = self._screendump_until_change(
                "04_move_resize", shot_raised, 0.0005, reasons, timeout=1.0
            )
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


            # ── 5b. Event-driven idle zero-spin check (WB-1 / TEST-1 testchan metric) ──
            case_name = "wm_idle_zero_spin"
            self.log(f"  [wm smp={self.smp}] {case_name}")
            if isinstance(self.session, MachineSession):
                # wm_main.c rate-limits wm.loop_wakes metric frames to >= 1000ms.
                # Establish a fresh baseline metric first, then observe a 1.05s idle window.
                self.session.reader.poll()
                idx0 = len(self.session.reader.result.events)
                time.sleep(1.05)
                self._move_rel(2, 0)
                ev0 = self.session.wait_for_event(
                    "metric",
                    case_id="wm.loop_wakes",
                    timeout=4.0,
                    from_index=idx0,
                )
                if ev0 is None or "wakes" not in ev0:
                    return self._fail(reasons, outcomes, case_name, f"missing baseline wm.loop_wakes metric on testchan: {ev0}")
                wakes_before = int(ev0["wakes"])
                idx1 = len(self.session.reader.result.events)
                time.sleep(1.05)
                self._move_rel(2, 0)
                ev1 = self.session.wait_for_event(
                    "metric",
                    case_id="wm.loop_wakes",
                    timeout=4.0,
                    from_index=idx1,
                )
                if ev1 is None or "wakes" not in ev1:
                    return self._fail(reasons, outcomes, case_name, f"missing post-idle wm.loop_wakes metric on testchan: {ev1}")
                wakes_after = int(ev1["wakes"])
                wake_delta = wakes_after - wakes_before
                if wake_delta > 3:
                    return self._fail(
                        reasons,
                        outcomes,
                        case_name,
                        f"idle 1.05s wake_delta={wake_delta} > 3 via testchan (before={wakes_before}, after={wakes_after})",
                    )
            else:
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

            shot_killed = self._screendump_until_change(
                "05_after_sigkill", shot_resized, 0.002, reasons
            )
            if shot_killed is None or surface_diff(shot_resized, shot_killed) < 0.002:
                return self._fail(reasons, outcomes, case_name, "screen did not repaint after client SIGKILL")
            outcomes.append({"smp": self.smp, "case": case_name, "status": "PASS"})

            # ── 7. Graceful shutdown & lease return ──
            case_name = "wm_graceful_shutdown"
            self.log(f"  [wm smp={self.smp}] {case_name}")
            ok, rc, _ = self._run_cmd_with_rc(
                "kill $(cat /tmp/gui_b.pid /tmp/demo_b.pid /tmp/wm.pid 2>/dev/null) 2>/dev/null; "
                "sleep 1; "
                "if [ -e /tmp/wm.sock ]; then echo SOCK_EXISTS; else echo SOCK_GONE; fi",
                timeout=self.cmd_timeout,
            )
            if not ok or "SOCK_GONE" not in _:
                return self._fail(reasons, outcomes, case_name, f"wm socket not cleaned up after shutdown (ok={ok})")

            # 确认显示租约已归还（/bin/test_display_owner hold 1 可正常跑通且无 panic）
            ok, rc, _ = self._run_cmd_with_rc("/bin/test_display_owner hold 1", timeout=self.cmd_timeout)
            if not ok or rc != 0:
                return self._fail(reasons, outcomes, case_name, f"post-wm display lease check failed (ok={ok}, rc={rc})")
            ok, rc, _ = self._run_cmd_with_rc("true", timeout=self.cmd_timeout)
            if not ok or rc != 0:
                return self._fail(reasons, outcomes, case_name, "guest unresponsive after wm shutdown")
            if not self._observe_check_panic(case_name, reasons):
                return self._fail(reasons, outcomes, case_name, "kernel panic detected")
            outcomes.append({"smp": self.smp, "case": case_name, "status": "PASS"})

            # ── 8. Independent wallpaper client lifecycle ──
            case_name = "wm_wallpaper_lifecycle"
            self.log(f"  [wm smp={self.smp}] {case_name}")
            ok_wp, rc_wp, wp_err = self._run_wm_wallpaper_lifecycle(reasons)
            if not ok_wp:
                return self._fail(reasons, outcomes, case_name, wp_err)
            outcomes.append({"smp": self.smp, "case": case_name, "status": "PASS"})

            # ── 9. Remote headless wm-viewer over SLIRP TCP v2 ──
            case_name = "wm_viewer_remote"
            self.log(f"  [wm smp={self.smp}] {case_name}")
            ok_vr, _, vr_err = self._run_wm_viewer_remote(reasons)
            if not ok_vr:
                return self._fail(reasons, outcomes, case_name, vr_err)
            outcomes.append({"smp": self.smp, "case": case_name, "status": "PASS"})
            if isinstance(self.session, MachineSession):
                session = self.session
                session.quit_testd(timeout=15.0)
                v2_res = session.finish_testchan()
                for perr in v2_res.errors:
                    reasons.append(f"testchan v2 {perr.kind}: {perr.detail}")
                if v2_res.failure_class:
                    reasons.append(f"testchan v2 failure_class={v2_res.failure_class}")
                self.close()
                fsck_ok, fsck_out = session.check_disk_fsck()
                if not fsck_ok:
                    reasons.append(f"post-exit e2fsck failed: {fsck_out}")
                else:
                    session.cleanup_scratch()
                if reasons:
                    return False, reasons, outcomes
            return True, reasons, outcomes
        finally:
            self.close()

    def _run_wm_layer_focus_and_clip(self, reasons: List[str]) -> Tuple[bool, int, str]:
        nonce = f"ly{uuid.uuid4().hex[:8]}"
        probe = f"/tmp/wm-probe-{nonce}.state"
        sock = "/tmp/wm-layer.sock"
        pidf = "/tmp/wm-layer.pid"
        ok, rc, _ = self._run_cmd_with_rc(
            f"rm -f {probe} {sock} {pidf} /tmp/ly_*.state /tmp/ly_*.pid; "
            f"/bin/wm --socket {sock} --probe {nonce} & printf '%s\\n' \"$!\" > {pidf}",
            timeout=self.cmd_timeout,
        )
        if not ok or rc != 0:
            return False, 1, "failed to launch wm for layer test"

        try:
            kv = self._wait_kv(
                probe,
                lambda d: d.get("ready") == "1",
                timeout=STARTUP_TIMEOUT_SECONDS,
            )
            if not kv:
                return False, 1, f"layer wm not ready: {kv}"
            self._run_cmd_with_rc(
                f"/bin/wm_wallpaper --socket {sock} >/dev/null 2>&1 & "
                f"printf '%s\\n' \"$!\" > /tmp/ly_wp.pid",
                timeout=self.cmd_timeout,
            )
            kv = self._wait_kv(
                probe,
                lambda d: d.get("wallpaper") == "1" and int(d.get("wallpaper_pid", "0")) > 0,
                timeout=STARTUP_TIMEOUT_SECONDS,
            )
            if not kv or kv.get("wallpaper") != "1":
                return False, 1, f"layer wm/wallpaper not ready: {kv}"

            # Launch NORMAL and TOP first and wait for work_top==64 so launch order is deterministic
            for cmd in (
                f"/bin/wm_demo --socket {sock} --title LyNorm --color 0x3366CC "
                f"--width 260 --height 160 --probe /tmp/ly_norm.state & printf '%s\\n' \"$!\" > /tmp/ly_norm.pid",
                f"/bin/wm_demo --socket {sock} --title LyTop --color 0x22AA44 "
                f"--layer top --height 64 --exclusive-zone 64 --probe /tmp/ly_top.state & printf '%s\\n' \"$!\" > /tmp/ly_top.pid",
            ):
                ok_c, rc_c, _ = self._run_cmd_with_rc(cmd, timeout=self.cmd_timeout)
                if not ok_c or rc_c != 0:
                    return False, 1, f"failed to launch layer client: {cmd}"

            kv = self._wait_kv(
                probe,
                lambda d: int(d.get("windows", "0")) >= 3 and int(d.get("work_top", "0")) == 64,
                timeout=STARTUP_TIMEOUT_SECONDS,
            )
            if not kv or int(kv.get("work_top", "0")) != 64:
                return False, 1, f"work_top did not become 64: {kv}"

            # Now launch centered OVERLAY (120x80) so it maps last and deterministically takes focus
            ok_c, rc_c, _ = self._run_cmd_with_rc(
                f"/bin/wm_demo --socket {sock} --title LyOv --color 0xDD4433 "
                f"--layer overlay --width 120 --height 80 --probe /tmp/ly_ov.state & printf '%s\\n' \"$!\" > /tmp/ly_ov.pid",
                timeout=self.cmd_timeout,
            )
            if not ok_c or rc_c != 0:
                return False, 1, "failed to launch overlay client"

            kv = self._wait_kv(
                probe,
                lambda d: int(d.get("windows", "0")) >= 4 and int(d.get("work_top", "0")) == 64,
                timeout=STARTUP_TIMEOUT_SECONDS,
            )
            if not kv or int(kv.get("work_top", "0")) != 64:
                return False, 1, f"overlay did not map with work_top=64: {kv}"

            all_wins = self._get_wm_windows(kv, include_passive=True)
            layers = [w.get("layer") for w in all_wins]
            if layers != [0, 1, 2, 3]:
                return False, 1, f"expected layers [0, 1, 2, 3], got {layers} ({all_wins})"

            norm_w = next(w for w in all_wins if w.get("title") == "LyNorm")
            top_w = next(w for w in all_wins if w.get("title") == "LyTop")
            ov_w = next(w for w in all_wins if w.get("title") == "LyOv")
            if norm_w["fy"] < 64:
                return False, 1, f"NORMAL window not pushed below work_top=64: {norm_w}"
            if int(kv.get("focused", "0")) != ov_w["id"]:
                return False, 1, f"expected OVERLAY focused ({ov_w['id']}), got {kv.get('focused')}"

            # Click TOP: TOP receives button event, focus stays on OVERLAY
            top_before = self._read_kv_file("/tmp/ly_top.state", timeout=3.0) or {}
            prev_btns = int(top_before.get("buttons", "0"))
            self._move_pointer_to(probe, top_w["cx"] + 40, top_w["cy"] + 20)
            self.qmp.input_events([qmp_btn_event(True, "left")])
            time.sleep(0.08)
            self.qmp.input_events([qmp_btn_event(False, "left")])
            top_after = self._wait_kv(
                "/tmp/ly_top.state",
                lambda d: int(d.get("buttons", "0")) > prev_btns,
                timeout=5.0,
            )
            if not top_after or int(top_after.get("buttons", "0")) <= prev_btns:
                return False, 1, f"TOP did not receive button event: before={top_before} after={top_after}"
            kv = self._read_kv_file(probe, timeout=3.0) or kv
            if int(kv.get("focused", "0")) != ov_w["id"]:
                return False, 1, f"clicking TOP stole focus from OVERLAY: {kv}"

            # Click NORMAL outside OVERLAY: focus switches to NORMAL, OVERLAY stays on top (layer 3)
            self._move_pointer_to(probe, norm_w["cx"] + 20, norm_w["cy"] + 20)
            self.qmp.input_events([qmp_btn_event(True, "left")])
            time.sleep(0.08)
            self.qmp.input_events([qmp_btn_event(False, "left")])
            kv = self._wait_kv(
                probe,
                lambda d: int(d.get("focused", "0")) == norm_w["id"],
                timeout=5.0,
            )
            if not kv or int(kv.get("focused", "0")) != norm_w["id"]:
                return False, 1, f"clicking NORMAL did not switch focus: {kv}"
            all_wins = self._get_wm_windows(kv, include_passive=True)
            if [w.get("layer") for w in all_wins] != [0, 1, 2, 3]:
                return False, 1, f"NORMAL raised past OVERLAY: {all_wins}"

            # Click OVERLAY to refocus, then kill it -> focus falls back to NORMAL
            self._move_pointer_to(probe, ov_w["cx"] + 20, ov_w["cy"] + 20)
            self.qmp.input_events([qmp_btn_event(True, "left")])
            time.sleep(0.08)
            self.qmp.input_events([qmp_btn_event(False, "left")])
            kv = self._wait_kv(probe, lambda d: int(d.get("focused", "0")) == ov_w["id"], timeout=5.0)
            if not kv or int(kv.get("focused", "0")) != ov_w["id"]:
                return False, 1, f"clicking OVERLAY did not focus it: {kv}"

            self._run_cmd_with_rc("kill $(cat /tmp/ly_ov.pid 2>/dev/null) 2>/dev/null; true", timeout=self.cmd_timeout)
            kv = self._wait_kv(
                probe,
                lambda d: int(d.get("focused", "0")) == norm_w["id"]
                and int(d.get("windows", "0")) == 3,
                timeout=6.0,
            )
            if not kv or int(kv.get("focused", "0")) != norm_w["id"]:
                return False, 1, f"focus did not fall back to NORMAL after OVERLAY close: {kv}"

            # Control node resize check on focused LyNorm (restore initial size afterwards)
            orig_cw, orig_ch = norm_w["cw"], norm_w["ch"]
            ok_rz, rc_rz, out_rz = self._run_cmd_with_rc(
                "echo '320 200' > /dev/wm/resize", timeout=self.cmd_timeout
            )
            if not ok_rz or rc_rz != 0:
                return False, 1, f"/dev/wm/resize write failed (ok={ok_rz} rc={rc_rz} out={out_rz!r})"
            kv_rz = self._wait_kv(
                probe,
                lambda d: any(
                    w.get("title") == "LyNorm" and w.get("cw") == 320 and w.get("ch") == 200
                    for w in self._get_wm_windows(d, include_passive=True)
                ),
                timeout=8.0,
            )
            if not kv_rz:
                return False, 1, "LyNorm did not resize to 320x200 via /dev/wm/resize"
            ok_rb, rc_rb, out_rb = self._run_cmd_with_rc(
                "cat /dev/wm/resize", timeout=self.cmd_timeout
            )
            if not ok_rb or rc_rb != 0 or out_rb.strip() != "320 200":
                return False, 1, f"/dev/wm/resize readback mismatch: ok={ok_rb} rc={rc_rb} out={out_rb!r}"
            ok_bad, rc_bad, _ = self._run_cmd_with_rc(
                "echo '10 10' > /dev/wm/resize", timeout=self.cmd_timeout
            )
            if ok_bad and rc_bad == 0:
                return False, 1, "/dev/wm/resize accepted out-of-range 10x10"
            self._run_cmd_with_rc(
                f"echo '{orig_cw} {orig_ch}' > /dev/wm/resize", timeout=self.cmd_timeout
            )
            self._wait_kv(
                probe,
                lambda d: any(
                    w.get("title") == "LyNorm" and w.get("cw") == orig_cw and w.get("ch") == orig_ch
                    for w in self._get_wm_windows(d, include_passive=True)
                ),
                timeout=8.0,
            )

            # Close TOP -> work_top returns to 0
            self._run_cmd_with_rc("kill $(cat /tmp/ly_top.pid 2>/dev/null) 2>/dev/null; true", timeout=self.cmd_timeout)
            kv = self._wait_kv(
                probe,
                lambda d: int(d.get("work_top", "1")) == 0
                and int(d.get("windows", "0")) == 2,
                timeout=6.0,
            )
            if not kv or int(kv.get("work_top", "1")) != 0:
                return False, 1, f"work_top did not reset to 0 after TOP close: {kv}"
            return True, 0, ""
        finally:
            self._run_cmd_with_rc(
                f"kill $(cat /tmp/ly_ov.pid /tmp/ly_top.pid /tmp/ly_norm.pid /tmp/ly_wp.pid {pidf} 2>/dev/null) 2>/dev/null; "
                f"sleep 1; rm -f {probe} {sock} {pidf} /tmp/ly_*.state /tmp/ly_*.pid /tmp/ly_wp.pid",
                timeout=self.cmd_timeout,
            )

    def _run_wm_viewer_remote(self, reasons: List[str]) -> Tuple[bool, int, str]:
        repo_root = Path(__file__).resolve().parent.parent
        viewer_bin = repo_root / "build" / "tools" / "wm-viewer" / "wm-viewer-headless"
        if not viewer_bin.is_file():
            return False, 1, f"wm-viewer-headless not found at {viewer_bin}"

        ppm_dir = self.run_dir / f"viewer_ppm_smp{self.smp}"
        ppm_dir.mkdir(parents=True, exist_ok=True)
        for old_ppm in ppm_dir.glob("*.ppm"):
            old_ppm.unlink(missing_ok=True)

        proc = subprocess.Popen(
            [str(viewer_bin), "--headless", "--listen", "127.0.0.1:0", "--dump-ppm", str(ppm_dir)],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        try:
            assert proc.stdout is not None
            port = 0
            line = proc.stdout.readline()
            m = re.search(r"WM_VIEWER_LISTEN\s+\S+:(\d+)", line)
            if m:
                port = int(m.group(1))
            if port <= 0:
                return False, 1, f"failed to parse wm-viewer-headless listen port from {line!r}"

            # Wait for DHCP lease in guest
            dhcp_ok = False
            deadline = time.monotonic() + 25.0
            while time.monotonic() < deadline:
                ok, rc, out = self._run_cmd_with_rc("/bin/ipaddr", timeout=self.cmd_timeout)
                if ok and rc == 0 and "10.0.2." in out:
                    dhcp_ok = True
                    break
                time.sleep(0.5)
            if not dhcp_ok:
                return False, 1, "guest did not acquire SLIRP DHCP address 10.0.2.x"

            ok, rc, _ = self._run_cmd_with_rc(
                f"rm -f /tmp/viewer_demo.state /tmp/viewer_demo.pid; "
                f"/bin/wm_demo --viewer-check --socket tcp://10.0.2.2:{port} "
                f"--width 80 --height 60 --color 0x123456 --probe /tmp/viewer_demo.state "
                f"& printf '%s\\n' \"$!\" > /tmp/viewer_demo.pid",
                timeout=self.cmd_timeout,
            )
            if not ok or rc != 0:
                return False, 1, f"failed to launch guest wm_demo --viewer-check (ok={ok}, rc={rc})"

            ppm_file: Optional[Path] = None
            deadline = time.monotonic() + 20.0
            while time.monotonic() < deadline:
                ppms = sorted(ppm_dir.glob("*.ppm"))
                if ppms:
                    ppm_file = ppms[0]
                    break
                time.sleep(0.15)
            if ppm_file is None:
                return False, 1, f"no PPM dumped by wm-viewer-headless in {ppm_dir}"

            surf = parse_ppm(ppm_file.read_bytes())
            if surf.width != 80 or surf.height != 60:
                return False, 1, f"unexpected remote PPM size {surf.width}x{surf.height}"
            if surf.pixel(20, 10) != (0x12, 0x34, 0x56):
                return False, 1, f"unexpected remote pixel at (20,10): {surf.pixel(20, 10)}"

            vkv = self._wait_kv(
                "/tmp/viewer_demo.state",
                lambda d: d.get("ready") == "1" and d.get("viewer_check") == "1",
                timeout=10.0,
            )
            if not vkv or vkv.get("viewer_check") != "1":
                return False, 1, f"guest viewer_check probe failed: {vkv}"
            return True, 0, ""
        finally:
            self._run_cmd_with_rc(
                "kill $(cat /tmp/viewer_demo.pid 2>/dev/null) 2>/dev/null; rm -f /tmp/viewer_demo.pid /tmp/viewer_demo.state",
                timeout=self.cmd_timeout,
            )
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=5)

    def _run_wm_wallpaper_lifecycle(self, reasons: List[str]) -> Tuple[bool, int, str]:
        # The compositor fills its background with the active Material 3
        # palette's surface (wm_render.c; default seed 0 = Sage light:
        # 0xFFF4F7F2 in libgfx/gfx_tokens.c), not the legacy wallpaper blue.
        bg_color = (0xF4, 0xF7, 0xF2)
        nonce = f"sh{uuid.uuid4().hex[:8]}"
        probe = f"/tmp/wm-probe-{nonce}.state"
        sock = "/tmp/wm-shell.sock"
        wmpid = "/tmp/wm-shell-wm.pid"
        shpid = "/tmp/wm-shell.pid"
        ok, rc, _ = self._run_cmd_with_rc(
            f"rm -f {probe} {sock} {wmpid} {shpid}; "
            f"/bin/wm --socket {sock} --probe {nonce} & printf '%s\\n' \"$!\" > {wmpid}",
            timeout=self.cmd_timeout,
        )
        if not ok or rc != 0:
            return False, 1, "failed to start wm for shell lifecycle"
        try:
            kv = self._wait_kv(probe, lambda d: d.get("ready") == "1", timeout=STARTUP_TIMEOUT_SECONDS)
            if not kv or int(kv.get("clients", "1")) != 0 or int(kv.get("windows", "1")) != 0:
                return False, 1, f"fresh wm not empty: {kv}"
            shot0 = self._screendump("shell_bg", reasons)
            if shot0 is None or shot0.pixel(20, 20) != bg_color:
                return False, 1, "wm did not draw pure background before shell"

            self._run_cmd_with_rc(
                f"/bin/wm_shell --socket {sock} & printf '%s\\n' \"$!\" > {shpid}",
                timeout=self.cmd_timeout,
            )
            kv = self._wait_kv(
                probe,
                lambda d: d.get("ready") == "1"
                and int(d.get("wallpaper", "0")) == 1
                and int(d.get("wallpaper_pid", "0")) > 0
                and int(d.get("windows", "0")) >= 3
                and int(d.get("work_top", "0")) == 0
                and int(d.get("work_bottom", "0")) == 62,
                timeout=STARTUP_TIMEOUT_SECONDS,
            )
            if not kv or kv.get("work_top") != "0" or kv.get("work_bottom") != "62":
                return False, 1, f"shell panels/wallpaper not mapped: {kv}"
            if kv.get("work_left") != "0" or kv.get("work_right") != "0":
                return False, 1, f"unexpected side reservations: {kv}"
            wins = self._get_wm_windows(kv, include_passive=True)
            by_title = {w.get("title"): w for w in wins}
            dock = by_title.get("wm_shell.dock")
            pill = by_title.get("wm_shell.status_pill")
            wall = by_title.get("Wallpaper")
            if not dock or dock.get("layer") != 2 or dock.get("zone") != 62 or dock.get("fh") != 62:
                return False, 1, f"bad wm_shell.dock window: {dock} ({wins})"
            if not pill or pill.get("layer") != 2 or pill.get("zone") != 0:
                return False, 1, f"bad wm_shell.status_pill window: {pill} ({wins})"
            if not wall or wall.get("layer") != 0 or wall.get("passive") != 1:
                return False, 1, f"bad Wallpaper window: {wall} ({wins})"
            wp_pid = int(kv.get("wallpaper_pid", "0"))
            if wall.get("pid") != wp_pid:
                return False, 1, f"wallpaper peer_pid mismatch: {kv} {wall}"
            ok_sh, rc_sh, sh_pid_out = self._run_cmd_with_rc(
                f"cat {shpid} 2>/dev/null", timeout=self.cmd_timeout
            )
            ok_st, rc_st, status_out = self._run_cmd_with_rc(
                f"cat /proc/{wp_pid}/status 2>/dev/null", timeout=self.cmd_timeout
            )
            sh_pid = sh_pid_out.strip().splitlines()[-1].strip() if ok_sh and rc_sh == 0 and sh_pid_out.strip() else ""
            ppid_line = next(
                (ln.strip() for ln in status_out.splitlines() if ln.startswith("PPid:")),
                "",
            )
            wp_ppid = ppid_line.split()[1] if len(ppid_line.split()) >= 2 else ""
            if not (ok_sh and rc_sh == 0 and ok_st and rc_st == 0 and sh_pid and wp_ppid == sh_pid):
                return False, 1, (
                    f"wallpaper PPid != desktop pid: wp={wp_ppid!r} shell={sh_pid!r} "
                    f"(rc_sh={rc_sh}, rc_st={rc_st})"
                )

            # Kill wallpaper -> solid fallback, shell panels stay.
            self._run_cmd_with_rc(f"kill -9 {wp_pid} 2>/dev/null; true", timeout=self.cmd_timeout)
            kv = self._wait_kv(
                probe,
                lambda d: d.get("wallpaper") == "0" and int(d.get("wallpaper_pid", "0")) == 0,
                timeout=8.0,
            )
            if not kv or kv.get("wallpaper") != "0":
                return False, 1, f"killed wallpaper not reclaimed: {kv}"
            shot1 = self._screendump("shell_fallback", reasons)
            if shot1 is None or shot1.pixel(20, 200) != bg_color:
                return False, 1, "expected solid background after wallpaper kill"

            # Stop shell: panels disappear, wm stays alive.
            self._run_cmd_with_rc(f"kill $(cat {shpid} 2>/dev/null) 2>/dev/null; true", timeout=self.cmd_timeout)
            kv = self._wait_kv(
                probe,
                lambda d: int(d.get("windows", "1")) == 0 and int(d.get("clients", "1")) == 0,
                timeout=8.0,
            )
            if not kv or int(kv.get("windows", "1")) != 0:
                return False, 1, f"shell cleanup did not remove windows: {kv}"
            self._run_cmd_with_rc(f"kill $(cat {wmpid} 2>/dev/null) 2>/dev/null; sleep 1; rm -f {probe} {sock} {wmpid} {shpid}", timeout=self.cmd_timeout)
        finally:
            self._run_cmd_with_rc(
                f"kill $(cat {shpid} {wmpid} 2>/dev/null) 2>/dev/null; sleep 1; rm -f {probe} {sock} {wmpid} {shpid}",
                timeout=self.cmd_timeout,
            )

        # Shell SIGKILL: parent-fd must make the wallpaper child exit even
        # though the shell had no chance to terminate it, and wm must
        # reclaim all shell panels.
        nonce_k = f"shk{uuid.uuid4().hex[:6]}"
        probe_k = f"/tmp/wm-probe-{nonce_k}.state"
        sock_k = "/tmp/wm-shell-kill.sock"
        wmpid_k = "/tmp/wm-shell-kill-wm.pid"
        shpid_k = "/tmp/wm-shell-kill.pid"
        self._run_cmd_with_rc(
            f"rm -f {probe_k} {sock_k} {wmpid_k} {shpid_k}; "
            f"/bin/wm --socket {sock_k} --probe {nonce_k} & "
            f"printf '%s\\n' \"$!\" > {wmpid_k}",
            timeout=self.cmd_timeout,
        )
        try:
            kv = self._wait_kv(probe_k, lambda d: d.get("ready") == "1",
                               timeout=STARTUP_TIMEOUT_SECONDS)
            if not kv:
                return False, 1, f"kill-scenario wm not ready: {kv}"
            self._run_cmd_with_rc(
                f"/bin/wm_shell --socket {sock_k} & "
                f"printf '%s\\n' \"$!\" > {shpid_k}",
                timeout=self.cmd_timeout,
            )
            kv = self._wait_kv(
                probe_k,
                lambda d: int(d.get("wallpaper", "0")) == 1
                and int(d.get("wallpaper_pid", "0")) > 0
                and int(d.get("windows", "0")) >= 3,
                timeout=STARTUP_TIMEOUT_SECONDS,
            )
            if not kv or kv.get("wallpaper") != "1":
                return False, 1, f"kill-scenario shell not mapped: {kv}"
            wp_pid_k = int(kv.get("wallpaper_pid", "0"))
            self._run_cmd_with_rc(
                f"kill -9 $(cat {shpid_k} 2>/dev/null) 2>/dev/null; true",
                timeout=self.cmd_timeout,
            )
            kv = self._wait_kv(
                probe_k,
                lambda d: int(d.get("windows", "1")) == 0
                and int(d.get("clients", "1")) == 0
                and d.get("wallpaper") == "0",
                timeout=8.0,
            )
            if not kv or kv.get("wallpaper") != "0" or int(kv.get("windows", "1")) != 0:
                return False, 1, f"shell SIGKILL left panels/wallpaper: {kv}"
            ok_gone, _, gone_out = self._run_cmd_with_rc(
                f"sleep 1; kill -0 {wp_pid_k} 2>/dev/null && echo WP_ALIVE || echo WP_GONE",
                timeout=self.cmd_timeout,
            )
            if not ok_gone or "WP_GONE" not in gone_out:
                return False, 1, f"wallpaper child survived shell SIGKILL: {gone_out!r}"
        finally:
            self._run_cmd_with_rc(
                f"kill $(cat {shpid_k} {wmpid_k} 2>/dev/null) 2>/dev/null; "
                f"sleep 1; rm -f {probe_k} {sock_k} {wmpid_k} {shpid_k}",
                timeout=self.cmd_timeout,
            )

        # Shell --no-wallpaper: panels map, wallpaper stays 0.
        nonce2 = f"shnw{uuid.uuid4().hex[:6]}"
        probe2 = f"/tmp/wm-probe-{nonce2}.state"
        sock2 = "/tmp/wm-shell-nw.sock"
        wmpid2 = "/tmp/wm-shell-nw-wm.pid"
        shpid2 = "/tmp/wm-shell-nw.pid"
        self._run_cmd_with_rc(
            f"rm -f {probe2} {sock2} {wmpid2} {shpid2}; "
            f"/bin/wm --socket {sock2} --probe {nonce2} & printf '%s\\n' \"$!\" > {wmpid2}",
            timeout=self.cmd_timeout,
        )
        kv2 = self._wait_kv(probe2, lambda d: d.get("ready") == "1",
                            timeout=STARTUP_TIMEOUT_SECONDS)
        if not kv2:
            self._run_cmd_with_rc(f"kill $(cat {wmpid2} 2>/dev/null) 2>/dev/null; true", timeout=self.cmd_timeout)
            return False, 1, f"--no-wallpaper wm not ready: {kv2}"
        self._run_cmd_with_rc(
            f"/bin/wm_shell --socket {sock2} --no-wallpaper & printf '%s\\n' \"$!\" > {shpid2}",
            timeout=self.cmd_timeout,
        )
        kv2 = self._wait_kv(
            probe2,
            lambda d: int(d.get("windows", "0")) >= 2 and int(d.get("work_top", "0")) == 0,
            timeout=STARTUP_TIMEOUT_SECONDS,
        )
        if not kv2 or int(kv2.get("windows", "0")) < 2:
            self._run_cmd_with_rc(f"kill $(cat {shpid2} {wmpid2} 2>/dev/null) 2>/dev/null; true", timeout=self.cmd_timeout)
            return False, 1, f"--no-wallpaper shell panels not mapped: {kv2}"
        time.sleep(0.8)
        kv2 = self._read_kv_file(probe2, timeout=3.0) or kv2
        if kv2.get("wallpaper") != "0" or int(kv2.get("wallpaper_pid", "0")) != 0:
            self._run_cmd_with_rc(f"kill $(cat {shpid2} {wmpid2} 2>/dev/null) 2>/dev/null; true", timeout=self.cmd_timeout)
            return False, 1, f"--no-wallpaper still launched wallpaper: {kv2}"
        self._run_cmd_with_rc(
            f"kill $(cat {shpid2} {wmpid2} 2>/dev/null) 2>/dev/null; sleep 1; rm -f {probe2} {sock2} {wmpid2} {shpid2}",
            timeout=self.cmd_timeout,
        )

        # Explicit custom PPM stretch via independent wm_wallpaper.
        ppm_path = "/tmp/wp_solid.ppm"
        self._run_cmd_with_rc(
            f"printf 'P6\\n2 2\\n255\\n"
            f"\\x22\\x44\\x66\\x22\\x44\\x66\\x22\\x44\\x66\\x22\\x44\\x66' > {ppm_path}",
            timeout=self.cmd_timeout,
        )
        nonce3 = f"wpppm{uuid.uuid4().hex[:6]}"
        probe3 = f"/tmp/wm-probe-{nonce3}.state"
        sock3 = "/tmp/wm-custom-wp.sock"
        pidf3 = "/tmp/wm-custom-wp.pid"
        self._run_cmd_with_rc(
            f"rm -f {probe3} {sock3} {pidf3}; "
            f"/bin/wm --socket {sock3} --probe {nonce3} & printf '%s\\n' \"$!\" > {pidf3}",
            timeout=self.cmd_timeout,
        )
        kv3 = self._wait_kv(probe3, lambda d: d.get("ready") == "1",
                            timeout=STARTUP_TIMEOUT_SECONDS)
        if not kv3:
            self._run_cmd_with_rc(f"kill $(cat {pidf3} 2>/dev/null) 2>/dev/null; true", timeout=self.cmd_timeout)
            return False, 1, f"custom PPM wm not ready: {kv3}"
        self._run_cmd_with_rc(
            f"/bin/wm_wallpaper --socket {sock3} --wallpaper {ppm_path} "
            f"--wallpaper-mode stretch >/dev/null 2>&1 &",
            timeout=self.cmd_timeout,
        )
        kv3 = self._wait_kv(
            probe3,
            lambda d: d.get("ready") == "1" and d.get("wallpaper") == "1",
            timeout=STARTUP_TIMEOUT_SECONDS,
        )
        if not kv3 or kv3.get("wallpaper") != "1":
            self._run_cmd_with_rc(f"kill $(cat {pidf3} 2>/dev/null) 2>/dev/null; true", timeout=self.cmd_timeout)
            return False, 1, f"custom PPM wallpaper did not map: {kv3}"
        wp_pid3 = int(kv3.get("wallpaper_pid", "0"))
        ppm_shot = None
        deadline = time.monotonic() + 5.0
        while time.monotonic() < deadline:
            s = self._screendump("wp_ppm_stretch", reasons)
            if s is not None and s.pixel(max(0, s.width - 20), max(0, s.height - 20)) == (0x22, 0x44, 0x66):
                ppm_shot = s
                break
            time.sleep(0.15)
        if ppm_shot is None:
            self._run_cmd_with_rc(f"kill $(cat {pidf3} 2>/dev/null) 2>/dev/null; true", timeout=self.cmd_timeout)
            return False, 1, "stretch PPM wallpaper did not show expected RGB 0x224466"
        ok_stop, _, stop_out = self._run_cmd_with_rc(
            f"W=$(cat {pidf3}); kill $W 2>/dev/null; sleep 2; "
            f"[ -e {sock3} ] && echo SOCK_EXISTS || echo SOCK_GONE; "
            f"kill -0 {wp_pid3} 2>/dev/null && echo WP_ALIVE || echo WP_GONE; "
            f"kill -0 $W 2>/dev/null && echo WM_ALIVE || echo WM_GONE; "
            f"rm -f {probe3} {pidf3} {ppm_path}",
            timeout=self.cmd_timeout,
        )
        if not ok_stop or "SOCK_GONE" not in stop_out or "WP_GONE" not in stop_out:
            return False, 1, f"custom wallpaper wm shutdown leak: {stop_out!r}"
        return True, 0, ""

    def close(self) -> None:
        if isinstance(self.session, MachineSession):
            if self.qmp is not None and self.qmp is not self.session.qmp:
                try:
                    self.qmp.close()
                except Exception:
                    pass
            self.qmp = None
            try:
                self.session.stop()
            except Exception:
                pass
            self.session = None
            return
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
    arch: str = "x86_64",
    qemu_bin: Optional[str] = None,
    event_trace: bool = False,
    trace_smoke: Optional[str] = None,
) -> Tuple[bool, Dict[int, List[str]]]:
    _install_signal_handlers()
    suite_name = "aarch64-wm" if arch == "aarch64" else "wm"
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

            archive = RunArchive.create(build_dir=Path(build_dir), suite=suite_name)
        except Exception as exc:
            log(f"  [{suite_name}] warning: could not create RunArchive: {exc}")

    ok = True
    for smp in target_cpus:
        log(f"  [{suite_name}] === Running SMP={smp} matrix (arch={arch}) ===")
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
            arch=arch,
            qemu_bin=qemu_bin,
            event_trace=event_trace,
            trace_smoke=trace_smoke,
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
        write_suite_report(
            archive,
            suite=suite_name,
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
    ap.add_argument("--arch", choices=("x86_64", "aarch64"), default="x86_64")
    ap.add_argument("--qemu", default=None)
    ap.add_argument("--image", default=os.environ.get("DISK_IMG", "disk.img"))
    ap.add_argument("--firmware", default=os.environ.get("OVMF_FIRMWARE", ""))
    ap.add_argument("--build-dir", default=os.environ.get("OS01_BUILD_DIR"))
    ap.add_argument("--timeout", type=int, default=240)
    ap.add_argument("--cpus", nargs="+", type=int, default=list(CORE_MATRIX))
    # OSREF-5 ①: --event-trace adds /proc/trace captures (make test-event-trace);
    # --trace-smoke boots the one given configuration, checks it and exits.
    trace = ap.add_mutually_exclusive_group()
    trace.add_argument(
        "--event-trace", action="store_true",
        help="capture /proc/trace around the WM run and check it (needs --cpus 2)")
    trace.add_argument(
        "--trace-smoke", choices=("disabled", "single"), default=None,
        help="tracing compiled out (absent /proc/trace) or a one-CPU traced kernel")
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
        arch=args.arch,
        qemu_bin=args.qemu,
        event_trace=args.event_trace,
        trace_smoke=args.trace_smoke,
    )
    if not ok:
        for smp in sorted(reasons):
            for r in reasons[smp]:
                print(f"FAIL [smp={smp}]: {r}", file=sys.stderr)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
