"""qemutests/harness/machine.py — Unified MachineProfile & MachineSession lifecycle."""
from __future__ import annotations

import shutil
import subprocess
import tempfile
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

from qemutests.harness.disk_inspect import prepare_scratch_image
from qemutests.harness.forensics import capture_forensics
from qemutests.harness.proto_v2 import TestChanReader, TestChanResult
from qemutests.harness.qemu_cmd import build_qemu_aarch64, build_qemu_x86
from qemutests.harness.qmp import QmpClient, QmpError


@dataclass
class MachineProfile:
    arch: str  # "x86_64" | "aarch64"
    firmware: str
    image: str
    cpus: int = 2
    memory: int | str = "512"
    snapshot: bool = True
    pvpanic: bool = False
    fw_cfg_test: str | None = None
    has_display: bool = False
    modern_virtio_mmio: bool = False
    dtb: str | None = None
    kernel_elf: str | None = None
    plan_text: str | None = None
    qemu_bin: str | None = None
    extra_qemu_args: list[str] = field(default_factory=list)


class MachineSession:
    """Context manager managing QEMU process, testchan log, QMP socket, and forensics."""

    def __init__(self, profile: MachineProfile, run_dir: str | Path | None = None) -> None:
        self.profile = profile
        self._owns_dir = run_dir is None
        self.run_dir = Path(run_dir) if run_dir is not None else Path(tempfile.mkdtemp(prefix="os01-ms-"))
        self.run_dir.mkdir(parents=True, exist_ok=True)
        self.serial_log = self.run_dir / "serial.log"
        self.qemu_log = self.run_dir / "qemu.log"
        self.testchan_log = self.run_dir / "testchan.log"
        cand_qmp = self.run_dir / "qmp.sock"
        if len(str(cand_qmp).encode("utf-8")) >= 100:
            self._qmp_tmp_dir: Path | None = Path(tempfile.mkdtemp(prefix="os01qmp-"))
            self.qmp_socket = self._qmp_tmp_dir / "qmp.sock"
        else:
            self._qmp_tmp_dir = None
            self.qmp_socket = cand_qmp
        self.proc: subprocess.Popen[bytes] | None = None
        self.qmp: QmpClient | None = None
        self.reader = TestChanReader(self.testchan_log)
        self._event_cursor = 0
        self._serial_fp: Any = None
        self._qemu_fp: Any = None
        self._forensics_captured = False
        self._active_image: str = profile.image
        self._active_snapshot: bool = profile.snapshot

    def build_command(self) -> list[str]:
        if self.profile.arch == "x86_64":
            kw: dict[str, Any] = {}
            if self.profile.qemu_bin:
                kw["qemu"] = self.profile.qemu_bin
            return build_qemu_x86(
                firmware=self.profile.firmware,
                image=self._active_image,
                smp=self.profile.cpus,
                memory=self.profile.memory,
                serial="file",
                serial_path=str(self.serial_log),
                snapshot=self._active_snapshot,
                qmp_socket=str(self.qmp_socket),
                testchan_log=str(self.testchan_log),
                pvpanic=self.profile.pvpanic,
                fw_cfg_test=self.profile.fw_cfg_test,
                extra=self.profile.extra_qemu_args,
                **kw,
            )
        if self.profile.arch == "aarch64":
            kw = {}
            if self.profile.qemu_bin:
                kw["qemu"] = self.profile.qemu_bin
            return build_qemu_aarch64(
                firmware=self.profile.firmware,
                image=self._active_image,
                cpus=self.profile.cpus,
                memory=self.profile.memory,
                dtb=self.profile.dtb,
                snapshot=self._active_snapshot,
                qmp_socket=str(self.qmp_socket),
                testchan_log=str(self.testchan_log),
                pvpanic=self.profile.pvpanic,
                fw_cfg_test=self.profile.fw_cfg_test,
                modern_virtio_mmio=self.profile.modern_virtio_mmio,
                extra=self.profile.extra_qemu_args,
                **kw,
            )
        raise ValueError(f"unsupported arch: {self.profile.arch}")

    def start(self, plan_text: str | None = None) -> None:
        effective_plan = plan_text if plan_text is not None else self.profile.plan_text
        if effective_plan is not None:
            scratch = prepare_scratch_image(self.profile.image, self.run_dir, plan_text=effective_plan)
            self._active_image = str(scratch)
        cmd = self.build_command()
        self._qemu_fp = self.qemu_log.open("wb")
        if self.profile.arch == "x86_64":
            # build_qemu_x86 uses -serial file:<serial_log>; keep Popen stdio separate
            stdout_target = self._qemu_fp
            stderr_target = subprocess.STDOUT
        else:
            # build_qemu_aarch64 uses -serial stdio
            self._serial_fp = self.serial_log.open("wb")
            stdout_target = self._serial_fp
            stderr_target = self._qemu_fp
        self.proc = subprocess.Popen(
            cmd,
            stdout=stdout_target,
            stderr=stderr_target,
            stdin=subprocess.DEVNULL,
        )
        self.qmp = QmpClient(self.qmp_socket)
        try:
            self.qmp.connect(wait_timeout=5.0)
        except QmpError:
            self.qmp = None

    def _scan_events_from_cursor(self, ev_type: str, case_id: str | None) -> dict[str, Any] | None:
        events = self.reader.result.events
        while self._event_cursor < len(events):
            p = events[self._event_cursor].payload
            self._event_cursor += 1
            if (p.get("ev") or p.get("type")) == ev_type:
                if case_id is None or (p.get("id") or p.get("case")) == case_id:
                    return p
        return None

    def wait_for_event(self, ev_type: str, *, case_id: str | None = None, timeout: float = 30.0) -> dict[str, Any] | None:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            hit = self._scan_events_from_cursor(ev_type, case_id)
            if hit is not None:
                return hit
            self.reader.poll()
            hit = self._scan_events_from_cursor(ev_type, case_id)
            if hit is not None:
                return hit
            if self.proc is not None and self.proc.poll() is not None:
                # Drain any trailing events flushed right before QEMU exit
                self.reader.poll()
                return self._scan_events_from_cursor(ev_type, case_id)
            time.sleep(0.05)
        return None

    def capture_failure(self, reason: str, panic_event: dict[str, Any] | None = None) -> dict[str, Any]:
        self._forensics_captured = True
        return capture_forensics(
            self.qmp,
            self.run_dir,
            arch=self.profile.arch,
            reason=reason,
            kernel_elf=self.profile.kernel_elf,
            has_display=self.profile.has_display,
            panic_event=panic_event,
        )

    def finish_testchan(self) -> TestChanResult:
        return self.reader.finish()

    def stop(self) -> None:
        if self.qmp is not None:
            self.qmp.quit()
            self.qmp = None
        if self.proc is not None:
            if self.proc.poll() is None:
                self.proc.terminate()
                try:
                    self.proc.wait(timeout=3.0)
                except subprocess.TimeoutExpired:
                    self.proc.kill()
                    self.proc.wait(timeout=3.0)
            self.proc = None
        if self._serial_fp is not None:
            self._serial_fp.close()
            self._serial_fp = None
        if self._qemu_fp is not None:
            self._qemu_fp.close()
            self._qemu_fp = None
        if self._qmp_tmp_dir is not None:
            shutil.rmtree(self._qmp_tmp_dir, ignore_errors=True)
            self._qmp_tmp_dir = None

    def __enter__(self) -> "MachineSession":
        self.start()
        return self

    def __exit__(self, exc_type, exc, tb) -> None:
        if exc_type is not None and not self._forensics_captured:
            self.capture_failure(f"exception:{exc_type.__name__}")
        self.stop()
        if self._owns_dir and exc_type is None and not self._forensics_captured:
            shutil.rmtree(self.run_dir, ignore_errors=True)
