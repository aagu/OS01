"""qemutests/harness/machine.py — Unified MachineProfile & MachineSession lifecycle."""
from __future__ import annotations

import shutil
import socket
import subprocess
import tempfile
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

from qemutests.harness.disk_inspect import check_ext2_fsck, prepare_scratch_image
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
    writable: bool = False
    pvpanic: bool = False
    fw_cfg_test: str | None = None
    has_display: bool = False
    modern_virtio_mmio: bool = False
    dtb: str | None = None
    kernel_elf: str | None = None
    plan_text: str | None = None
    qemu_bin: str | None = None
    interactive: bool = False
    pci_rng: bool = True
    usb_input: str = "off"
    gic_version: int = 2
    serial_stdin: bool = False
    machine: str | None = None
    no_shutdown: bool = True
    storage: str | None = None
    ahci_image: str | None = None
    decoy_image: str | None = None
    usb_speed: str = "2.0"
    usb_readonly: bool = True
    usb_hub: bool = False
    readonly: bool = False
    extra_qemu_args: list[str] = field(default_factory=list)


class MachineSession:
    """Context manager managing QEMU process, testchan log, QMP socket, interactive RPC, and forensics."""

    def __init__(
        self,
        profile: MachineProfile,
        run_dir: str | Path | None = None,
        *,
        timeout_s: float | None = None,
        argv_override: list[str] | tuple[str, ...] | None = None,
        qmp_timeout: float = 5.0,
    ) -> None:
        self.profile = profile
        self.timeout_s: float | None = timeout_s
        self._argv_override: list[str] | None = (
            list(argv_override) if argv_override is not None else None
        )
        self._qmp_timeout: float = float(qmp_timeout)
        self.deadline: float = float("inf")
        self._serial_cursor: int = 0
        self._owns_dir = run_dir is None
        self.run_dir = Path(run_dir) if run_dir is not None else Path(tempfile.mkdtemp(prefix="os01-ms-"))
        self.run_dir.mkdir(parents=True, exist_ok=True)
        self.serial_log = self.run_dir / "serial.log"
        self.qemu_log = self.run_dir / "qemu.log"
        self.testchan_log = self.run_dir / "testchan.log"
        cand_qmp = self.run_dir / "qmp.sock"
        cand_ctl = self.run_dir / "testctl.sock"
        if len(str(cand_qmp).encode("utf-8")) >= 100 or len(str(cand_ctl).encode("utf-8")) >= 100:
            self._qmp_tmp_dir: Path | None = Path(tempfile.mkdtemp(prefix="os01qmp-"))
            self.qmp_socket = self._qmp_tmp_dir / "qmp.sock"
            self.testctl_socket = self._qmp_tmp_dir / "testctl.sock"
        else:
            self._qmp_tmp_dir = None
            self.qmp_socket = cand_qmp
            self.testctl_socket = cand_ctl
        self.proc: subprocess.Popen[bytes] | None = None
        self.qmp: QmpClient | None = None
        self._ctl_sock: socket.socket | None = None
        self.reader = TestChanReader(self.testchan_log)
        self._event_cursor = 0
        self._serial_fp: Any = None
        self._qemu_fp: Any = None
        self._forensics_captured = False
        self._active_image: str = profile.image
        self._active_snapshot: bool = profile.snapshot
        self._exec_seq = 0
        self._returncode: int | None = None
        self.stopped_by_runner: bool = False
        self.timed_out: bool = False
        self.argv: list[str] = []

    @property
    def returncode(self) -> int | None:
        if self.proc is not None:
            polled = self.proc.poll()
            if polled is not None:
                self._returncode = polled
        return self._returncode

    @returncode.setter
    def returncode(self, value: int | None) -> None:
        self._returncode = value

    def build_command(self) -> list[str]:
        if self._argv_override is not None:
            return list(self._argv_override)
        ctl_sock = str(self.testctl_socket) if self.profile.interactive else None
        if self.profile.arch == "x86_64":
            kw: dict[str, Any] = {}
            if self.profile.qemu_bin:
                kw["qemu"] = self.profile.qemu_bin
            if self.profile.usb_input != "off":
                kw["usb_input"] = self.profile.usb_input
            if self.profile.machine:
                kw["machine"] = self.profile.machine
            if self.profile.storage is not None:
                kw["storage"] = self.profile.storage
            if self.profile.ahci_image is not None:
                kw["ahci_image"] = self.profile.ahci_image
            if self.profile.usb_speed != "2.0":
                kw["usb_speed"] = self.profile.usb_speed
            if not self.profile.usb_readonly:
                kw["usb_readonly"] = self.profile.usb_readonly
            if self.profile.usb_hub:
                kw["usb_hub"] = self.profile.usb_hub
            if self.profile.readonly:
                kw["readonly"] = self.profile.readonly
            return build_qemu_x86(
                firmware=self.profile.firmware,
                image=self._active_image,
                smp=self.profile.cpus,
                memory=self.profile.memory,
                serial=("stdio" if self.profile.serial_stdin else "file"),
                serial_path=(None if self.profile.serial_stdin else str(self.serial_log)),
                snapshot=self._active_snapshot,
                qmp_socket=str(self.qmp_socket),
                testchan_log=str(self.testchan_log),
                testctl_socket=ctl_sock,
                pvpanic=self.profile.pvpanic,
                fw_cfg_test=self.profile.fw_cfg_test,
                no_shutdown=self.profile.no_shutdown,
                extra=self.profile.extra_qemu_args,
                **kw,
            )
        if self.profile.arch == "aarch64":
            kw = {}
            if self.profile.qemu_bin:
                kw["qemu"] = self.profile.qemu_bin
            if self.profile.machine:
                kw["machine"] = self.profile.machine
            if self.profile.storage is not None:
                kw["storage"] = self.profile.storage
            if self.profile.decoy_image is not None:
                kw["decoy_image"] = self.profile.decoy_image
            if not self.profile.usb_readonly:
                kw["usb_readonly"] = self.profile.usb_readonly
            if self.profile.usb_hub:
                kw["usb_hub"] = self.profile.usb_hub
            return build_qemu_aarch64(
                firmware=self.profile.firmware,
                image=self._active_image,
                cpus=self.profile.cpus,
                memory=self.profile.memory,
                dtb=self.profile.dtb,
                snapshot=self._active_snapshot,
                writable=self.profile.writable,
                qmp_socket=str(self.qmp_socket),
                testchan_log=str(self.testchan_log),
                testctl_socket=ctl_sock,
                pvpanic=self.profile.pvpanic,
                fw_cfg_test=self.profile.fw_cfg_test,
                modern_virtio_mmio=self.profile.modern_virtio_mmio,
                pci_rng=self.profile.pci_rng,
                usb_input=self.profile.usb_input,
                gic_version=self.profile.gic_version,
                no_shutdown=self.profile.no_shutdown,
                extra=self.profile.extra_qemu_args,
                **kw,
            )
        raise ValueError(f"unsupported arch: {self.profile.arch}")

    def _connect_ctl_socket(self, wait_timeout: float = 5.0) -> None:
        deadline = time.monotonic() + wait_timeout
        last_err: OSError | None = None
        while time.monotonic() < deadline:
            if self.testctl_socket.exists():
                sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                try:
                    sock.connect(str(self.testctl_socket))
                    sock.setblocking(False)
                    self._ctl_sock = sock
                    return
                except OSError as exc:
                    last_err = exc
                    sock.close()
            time.sleep(0.05)
        raise RuntimeError(f"failed to connect testctl socket {self.testctl_socket}: {last_err}")

    def _drain_ctl_rx(self) -> None:
        """Discard echoed/mirrored bytes on testctl socket (testchan.log is authoritative)."""
        if self._ctl_sock is None:
            return
        self._ctl_sock.setblocking(False)
        while True:
            try:
                chunk = self._ctl_sock.recv(4096)
                if not chunk:
                    break
            except BlockingIOError:
                break
            except OSError:
                break

    def start(self, plan_text: str | None = None) -> None:
        effective_plan = plan_text if plan_text is not None else self.profile.plan_text
        if self.profile.interactive and effective_plan is None:
            effective_plan = "suite=interactive\nmode=interactive\n"
        if effective_plan is not None:
            scratch = prepare_scratch_image(self.profile.image, self.run_dir, plan_text=effective_plan)
            self._active_image = str(scratch)
        cmd = self.build_command()
        self.argv = list(cmd)
        self._qemu_fp = self.qemu_log.open("wb")
        if self.profile.arch == "x86_64" and not self.profile.serial_stdin:
            # build_qemu_x86 uses -serial file:<serial_log>; keep Popen stdio separate
            stdout_target = self._qemu_fp
            stderr_target = subprocess.STDOUT
        else:
            # build_qemu_aarch64 uses -serial stdio
            self._serial_fp = self.serial_log.open("wb")
            stdout_target = self._serial_fp
            stderr_target = self._qemu_fp
        self._serial_cursor = 0
        self.deadline = (
            time.monotonic() + float(self.timeout_s)
            if self.timeout_s is not None
            else float("inf")
        )
        self.proc = subprocess.Popen(
            cmd,
            stdout=stdout_target,
            stderr=stderr_target,
            stdin=subprocess.PIPE if self.profile.serial_stdin else subprocess.DEVNULL,
        )
        qmp_sock_path: Path | None = None
        if "-qmp" in cmd:
            qmp_idx = cmd.index("-qmp")
            if qmp_idx + 1 < len(cmd) and cmd[qmp_idx + 1].startswith("unix:"):
                qmp_sock_path = Path(cmd[qmp_idx + 1][5:].split(",", 1)[0])
            else:
                qmp_sock_path = self.qmp_socket
        if qmp_sock_path is not None:
            self.qmp = QmpClient(qmp_sock_path, timeout=self._qmp_timeout)
            try:
                self.qmp.connect(
                    wait_timeout=self._qmp_timeout,
                    abort_if=lambda: self.proc is not None and self.proc.poll() is not None,
                )
            except QmpError:
                self.qmp = None
        else:
            self.qmp = None
        if self.profile.interactive:
            self._connect_ctl_socket(wait_timeout=5.0)

    def send_ctl(self, line: str) -> None:
        if self._ctl_sock is None:
            raise RuntimeError("interactive control channel is not connected (set interactive=True)")
        self._drain_ctl_rx()
        payload = (line.rstrip("\r\n") + "\n").encode("utf-8")
        self._ctl_sock.settimeout(2.0)
        try:
            self._ctl_sock.sendall(payload)
        finally:
            self._ctl_sock.setblocking(False)

    def wait_for_event(
        self,
        ev_type: str | tuple[str, ...],
        *,
        case_id: str | None = None,
        timeout: float = 30.0,
        from_index: int = 0,
    ) -> dict[str, Any] | None:
        wanted = (ev_type,) if isinstance(ev_type, str) else ev_type
        deadline = time.monotonic() + timeout
        scan_idx = from_index
        while time.monotonic() < deadline:
            self._drain_ctl_rx()
            self.reader.poll()
            all_events = self.reader.result.events
            while scan_idx < len(all_events):
                p = all_events[scan_idx].payload
                scan_idx += 1
                if (p.get("ev") or p.get("type")) in wanted:
                    if case_id is None or (p.get("id") or p.get("case")) == case_id:
                        return p
            if self.proc is not None and self.proc.poll() is not None:
                self.reader.poll()
                all_events = self.reader.result.events
                while scan_idx < len(all_events):
                    p = all_events[scan_idx].payload
                    scan_idx += 1
                    if (p.get("ev") or p.get("type")) in wanted:
                        if case_id is None or (p.get("id") or p.get("case")) == case_id:
                            return p
                break
            time.sleep(0.02)
        return None

    def wait_ready(self, timeout: float = 30.0) -> dict[str, Any]:
        ev = self.wait_for_event("ready", timeout=timeout)
        if ev is None:
            raise TimeoutError(f"timed out waiting for testd interactive ready event ({timeout}s)")
        return ev

    def get_step_output(self, step_id: str) -> str:
        self.reader.poll()
        return self.reader.get_output(step_id)

    def read_serial(self) -> str:
        if not self.serial_log.exists():
            return ""
        try:
            return self.serial_log.read_text(encoding="utf-8", errors="replace")
        except OSError:
            return ""

    def write_serial(self, data: bytes | str) -> None:
        if self.proc is None or self.proc.stdin is None:
            raise RuntimeError("serial stdin is not enabled (set serial_stdin=True)")
        payload = data.encode("utf-8") if isinstance(data, str) else data
        self.proc.stdin.write(payload)
        self.proc.stdin.flush()

    @property
    def text(self) -> str:
        return self.read_serial()

    def wait_serial(
        self,
        predicate,
        *,
        timeout: float = 30.0,
        poll_interval: float = 0.05,
    ) -> tuple[str, bool]:
        deadline = time.monotonic() + float(timeout)
        while True:
            text = self.read_serial()
            if predicate(text):
                return text, False
            if self.proc is not None and self.proc.poll() is not None:
                text = self.read_serial()
                if predicate(text):
                    return text, False
                return text, False
            if time.monotonic() >= deadline:
                self.timed_out = True
                return self.read_serial(), True
            time.sleep(poll_interval)

    def observe_serial(self, seconds: float, *, poll_interval: float = 0.05) -> str:
        if seconds <= 0:
            return self.read_serial()
        deadline = time.monotonic() + float(seconds)
        while time.monotonic() < deadline:
            if self.proc is not None and self.proc.poll() is not None:
                break
            time.sleep(min(poll_interval, max(0.0, deadline - time.monotonic())))
        return self.read_serial()

    def send(self, data: bytes | str) -> None:
        """Write raw bytes or UTF-8 text to guest serial stdin (requires serial_stdin=True)."""
        self.write_serial(data)

    def wait_for(
        self,
        predicate,
        *,
        timeout: float | None = None,
        poll_interval: float = 0.05,
    ) -> str:
        """Cursor-advancing serial wait compatible with incremental stage predicates."""
        if timeout is not None:
            deadline = time.monotonic() + float(timeout)
        elif self.deadline != float("inf"):
            deadline = self.deadline
        else:
            deadline = time.monotonic() + 30.0
        start_cursor = self._serial_cursor
        while True:
            full = self.read_serial()
            window = full[start_cursor:]
            if predicate(window):
                self._serial_cursor = len(full)
                return window
            if self.proc is not None and self.proc.poll() is not None:
                full = self.read_serial()
                window = full[start_cursor:]
                self._serial_cursor = len(full)
                if not predicate(window):
                    self.timed_out = True
                return window
            if time.monotonic() >= deadline:
                self.timed_out = True
                full = self.read_serial()
                self._serial_cursor = len(full)
                return full[start_cursor:]
            time.sleep(poll_interval)

    def observe(
        self,
        seconds: float | None = None,
        *,
        timeout_s: float | None = None,
        poll_interval: float = 0.05,
    ) -> str:
        """Observe serial output for ``seconds`` (or ``timeout_s``) and return newly appended text."""
        duration = seconds if seconds is not None else (timeout_s if timeout_s is not None else 0.0)
        start_cursor = self._serial_cursor
        full = self.observe_serial(duration, poll_interval=poll_interval)
        self._serial_cursor = len(full)
        return full[start_cursor:]

    def close(self) -> None:
        """Alias for stop() to support runner cleanup paths."""
        self.stop()

    def exec_cmd(
        self,
        cmd: str,
        *,
        step_id: str | None = None,
        timeout: float = 30.0,
    ) -> tuple[int, str]:
        if step_id is None:
            self._exec_seq += 1
            step_id = f"cmd_{self._exec_seq}"
        self.reader.poll()
        self.reader.result.outputs.pop(step_id, None)
        start_idx = len(self.reader.result.events)
        self.send_ctl(f"exec {step_id} {max(1, int(timeout))} {cmd}")
        ev = self.wait_for_event(
            ("pass", "fail"),
            case_id=step_id,
            timeout=timeout + 5.0,
            from_index=start_idx,
        )
        if ev is None:
            raise TimeoutError(f"testd exec timed out for step {step_id!r}: {cmd}")
        rc = 0 if (ev.get("ev") == "pass") else int(ev.get("rc", 1))
        return rc, self.get_step_output(step_id)

    def spawn_cmd(
        self,
        step_id: str,
        cmd: str,
        *,
        timeout: float = 15.0,
    ) -> int:
        self.reader.poll()
        start_idx = len(self.reader.result.events)
        self.send_ctl(f"spawn {step_id} {cmd}")
        ev = self.wait_for_event(
            ("spawned", "fail"),
            case_id=step_id,
            timeout=timeout,
            from_index=start_idx,
        )
        if ev is None:
            raise TimeoutError(f"testd spawn timed out for {step_id!r}: {cmd}")
        if ev.get("ev") != "spawned":
            raise RuntimeError(f"testd spawn failed for {step_id!r}: {ev}")
        return int(ev["pid"])

    def kill_cmd(
        self,
        step_id: str,
        sig: int = 15,
        *,
        timeout: float = 15.0,
    ) -> int:
        self.reader.poll()
        start_idx = len(self.reader.result.events)
        self.send_ctl(f"kill {step_id} {sig}")
        ev = self.wait_for_event(
            "killed",
            case_id=step_id,
            timeout=timeout,
            from_index=start_idx,
        )
        if ev is None:
            raise TimeoutError(f"testd kill timed out for {step_id!r}")
        return int(ev.get("rc", 0))

    def wait_shutdown(self, timeout: float = 5.0) -> bool:
        """Wait for QEMU QMP SHUTDOWN event or guest process exit."""
        deadline = time.monotonic() + float(timeout)
        while time.monotonic() < deadline:
            if self.proc is not None and self.proc.poll() is not None:
                return True
            if self.qmp is not None:
                for ev in self.qmp.poll_events(timeout=0.05):
                    if ev.get("event") == "SHUTDOWN":
                        return True
            else:
                time.sleep(0.05)
        return self.proc is not None and self.proc.poll() is not None

    def quit_testd(self, timeout: float = 10.0, *, wait_shutdown: bool = True) -> None:
        self.reader.poll()
        start_idx = len(self.reader.result.events)
        self.send_ctl("quit")
        ev = self.wait_for_event("end", timeout=timeout, from_index=start_idx)
        if ev is None:
            raise TimeoutError(f"testd quit timed out waiting for end event ({timeout}s)")
        if wait_shutdown and self.qmp is not None:
            self.wait_shutdown(timeout=min(float(timeout), 5.0))

    def check_disk_fsck(self) -> tuple[bool, str]:
        """Run offline e2fsck -fn on the active disk image (call after stop())."""
        return check_ext2_fsck(self._active_image)

    def cleanup_scratch(self) -> None:
        """Remove per-run scratch image copy if one was created in run_dir."""
        if self._active_image != self.profile.image:
            try:
                Path(self._active_image).unlink(missing_ok=True)
            except OSError:
                pass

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

    def wait_exit(self, timeout: float = 5.0) -> int | None:
        """Wait for QEMU to exit on its own (e.g., ACPI _S5 / PSCI poweroff)."""
        if self.proc is None:
            return self.returncode
        try:
            self.returncode = self.proc.wait(timeout=timeout)
            return self.returncode
        except subprocess.TimeoutExpired:
            return None

    def stop(self) -> None:
        was_alive = self.proc is not None and self.proc.poll() is None
        if self.proc is not None and not was_alive:
            self.returncode = self.proc.returncode
        if self._ctl_sock is not None:
            try:
                self._ctl_sock.close()
            except OSError:
                pass
            self._ctl_sock = None
        if self.qmp is not None:
            self.qmp.quit()
            self.qmp = None
        if self.proc is not None:
            if self.proc.stdin is not None:
                try:
                    self.proc.stdin.close()
                except OSError:
                    pass
            if was_alive:
                self.stopped_by_runner = True
            if self.proc.poll() is None:
                self.proc.terminate()
                try:
                    self.proc.wait(timeout=3.0)
                except subprocess.TimeoutExpired:
                    self.proc.kill()
                    self.proc.wait(timeout=3.0)
            self.returncode = self.proc.returncode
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
