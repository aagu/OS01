"""qemutests/harness/qmp.py — Minimal dependency-free QEMU Machine Protocol client."""
from __future__ import annotations

import json
import socket
import sys
import time
from collections import deque
from pathlib import Path
from typing import Any, Callable

from qemutests.harness.ppm import Surface, parse_ppm


class QmpError(RuntimeError):
    """Raised on QMP protocol or transport failures."""


class QmpClient:
    """Line-oriented JSON client for a QEMU Unix-domain QMP socket."""

    def __init__(self, socket_path: str | Path, timeout: float = 5.0) -> None:
        self.socket_path = str(socket_path)
        self.timeout = timeout
        self._sock: socket.socket | None = None
        self._buf = bytearray()
        self.events: deque[dict[str, Any]] = deque(maxlen=64)
        self._events = self.events
        self.greeting: dict[str, Any] | None = None
        self.transcript: Path | None = None
        self._transcript_path: Path | None = None
        self._transcript_fp = None

    def _remaining(self, deadline: float) -> float:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError("QMP total deadline expired")
        return remaining

    def set_transcript(self, path: str | Path) -> None:
        self.close_transcript()
        self.transcript = Path(path)
        self._transcript_path = self.transcript
        try:
            self.transcript.parent.mkdir(parents=True, exist_ok=True)
            self._transcript_fp = self.transcript.open("a", encoding="utf-8")
        except OSError as exc:
            print(
                f"[qmp] warning: cannot write the QMP transcript to "
                f"{self.transcript}: {exc}",
                file=sys.stderr,
            )
            self._transcript_fp = None

    def close_transcript(self) -> None:
        if self._transcript_fp is not None:
            try:
                self._transcript_fp.close()
            except OSError:
                pass
            self._transcript_fp = None

    def _record_transcript(self, events: list[dict[str, Any]]) -> None:
        if self._transcript_fp is None:
            if self.transcript is None:
                return
            self.set_transcript(self.transcript)
            if self._transcript_fp is None:
                return
        line = json.dumps(
            {"command": "input-send-event", "events": events}, sort_keys=True
        )
        try:
            self._transcript_fp.write(line + "\n")
            self._transcript_fp.flush()
        except OSError as exc:
            print(
                f"[qmp] warning: cannot write the QMP transcript: {exc}",
                file=sys.stderr,
            )

    def connect(
        self,
        wait_timeout: float = 5.0,
        *,
        deadline: float | None = None,
        abort_if: Callable[[], bool] | None = None,
    ) -> None:
        end = (time.monotonic() + wait_timeout) if deadline is None else deadline
        last_err: Exception | None = None
        while time.monotonic() < end:
            if abort_if is not None and abort_if():
                break
            sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            sock.settimeout(self.timeout)
            try:
                sock.connect(self.socket_path)
                self._sock = sock
                break
            except OSError as exc:
                sock.close()
                last_err = exc
                time.sleep(0.05)
        if self._sock is None:
            raise QmpError(f"failed to connect to QMP socket {self.socket_path}: {last_err}")

        self.greeting = self._read_msg(timeout=self.timeout)
        self.execute("qmp_capabilities", deadline=end)

    def close(self) -> None:
        self.close_transcript()
        if self._sock is not None:
            try:
                self._sock.close()
            finally:
                self._sock = None

    def _read_msg(
        self, timeout: float | None = None, *, deadline: float | None = None
    ) -> dict[str, Any]:
        assert self._sock is not None, "QMP not connected"
        if deadline is not None:
            self._sock.settimeout(self._remaining(deadline))
        else:
            self._sock.settimeout(self.timeout if timeout is None else timeout)
        while True:
            idx = self._buf.find(b"\n")
            if idx >= 0:
                line = bytes(self._buf[:idx]).strip()
                del self._buf[: idx + 1]
                if not line:
                    continue
                return json.loads(line.decode("utf-8"))
            if deadline is not None:
                self._sock.settimeout(self._remaining(deadline))
            chunk = self._sock.recv(4096)
            if not chunk:
                raise QmpError("QMP connection closed")
            self._buf.extend(chunk)

    def execute(
        self,
        command: str,
        arguments: dict[str, Any] | None = None,
        *,
        deadline: float | None = None,
    ) -> Any:
        assert self._sock is not None, "QMP not connected"
        if deadline is None:
            deadline = time.monotonic() + self.timeout
        req: dict[str, Any] = {"execute": command}
        if arguments is not None:
            req["arguments"] = arguments
        self._sock.settimeout(self._remaining(deadline))
        self._sock.sendall((json.dumps(req) + "\n").encode("utf-8"))
        while True:
            msg = self._read_msg(deadline=deadline)
            if "event" in msg:
                self.events.append(msg)
                continue
            if "error" in msg:
                raise QmpError(f"{command}: {msg['error']}")
            if "return" in msg:
                return msg["return"]

    def cmd(
        self,
        name: str,
        args: dict[str, Any] | None = None,
        *,
        deadline: float | None = None,
    ) -> Any:
        """Alias for execute."""
        return self.execute(name, args, deadline=deadline)

    def query_status(self) -> dict[str, Any]:
        return self.execute("query-status")

    def info_registers(self) -> str:
        return str(self.execute("human-monitor-command", {"command-line": "info registers"}))

    def screendump(self, path: str | Path) -> Surface:
        self.execute("screendump", {"filename": str(path)})
        return parse_ppm(Path(path).read_bytes())

    def input_events(
        self, events: list[dict[str, Any]], *, deadline: float | None = None
    ) -> None:
        self._record_transcript(events)
        if deadline is not None:
            self.execute("input-send-event", {"events": events}, deadline=deadline)
        else:
            self.execute("input-send-event", {"events": events})

    def poll_events(self, timeout: float = 0.0) -> list[dict[str, Any]]:
        if self._sock is None:
            return []
        deadline = time.monotonic() + timeout
        found: list[dict[str, Any]] = []
        while True:
            rem = deadline - time.monotonic()
            if rem <= 0 and found:
                break
            wait = max(0.01, rem) if timeout > 0 else 0.01
            try:
                msg = self._read_msg(timeout=wait)
            except (TimeoutError, socket.timeout, BlockingIOError):
                break
            except QmpError:
                if found:
                    break
                raise
            if "event" in msg:
                self.events.append(msg)
                found.append(msg)
            if timeout <= 0:
                break
        return found

    def wait_event(
        self,
        event_name: str,
        predicate: Callable[[dict[str, Any]], bool] | None = None,
        *,
        deadline: float | None = None,
    ) -> dict[str, Any]:
        end = (time.monotonic() + self.timeout) if deadline is None else deadline
        while True:
            for idx, ev in enumerate(self.events):
                if ev.get("event") == event_name and (predicate is None or predicate(ev)):
                    del self.events[idx]
                    return ev
            rem = end - time.monotonic()
            if rem <= 0:
                raise TimeoutError(f"timed out waiting for QMP event {event_name!r}")
            self.poll_events(timeout=min(0.05, rem))

    def quit(self) -> None:
        if self._sock is None:
            return
        try:
            self.execute("quit")
        except (QmpError, OSError):
            pass
        finally:
            self.close()
