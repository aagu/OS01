"""qemutests/harness/proto_v2.py — OS01EV v2 framed structured test protocol parser.

Wire format (LF-terminated):
    @OS01EV v=2 seq=<uint64_dec> crc=<4_hex_lower> <json_payload>\\n

CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF) over the UTF-8 payload bytes.
"""
from __future__ import annotations

import json
import re
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

MAX_PAYLOAD = 960
_FRAME_RE = re.compile(
    rb"^@OS01EV v=2 seq=([0-9]+) crc=([0-9a-f]{4}) (\{.*\})$"
)


def crc16_ccitt_false(data: bytes) -> int:
    crc = 0xFFFF
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ 0x1021) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc


def format_v2_frame(seq: int, payload: dict[str, Any] | str | bytes) -> bytes:
    if isinstance(payload, dict):
        raw = json.dumps(payload, separators=(",", ":"), sort_keys=False).encode("utf-8")
    elif isinstance(payload, str):
        raw = payload.encode("utf-8")
    else:
        raw = payload
    if len(raw) > MAX_PAYLOAD:
        raise ValueError(f"payload exceeds {MAX_PAYLOAD} bytes: {len(raw)}")
    if b"\n" in raw or b"\r" in raw:
        raise ValueError("payload must not contain CR/LF")
    crc = crc16_ccitt_false(raw)
    return f"@OS01EV v=2 seq={seq} crc={crc:04x} ".encode("ascii") + raw + b"\n"


@dataclass
class V2Event:
    seq: int
    crc: int
    payload: dict[str, Any]
    raw_line: bytes


@dataclass
class ParseError:
    kind: str  # "malformed" | "crc_mismatch" | "seq_gap" | "invalid_json"
    detail: str
    raw_line: bytes = b""
    seq: int | None = None


@dataclass
class TestChanResult:
    suite: str | None = None
    events: list[V2Event] = field(default_factory=list)
    errors: list[ParseError] = field(default_factory=list)
    selected_required: set[str] = field(default_factory=set)
    selected_optional: set[str] = field(default_factory=set)
    passed: list[str] = field(default_factory=list)
    failed: list[str] = field(default_factory=list)
    skipped: list[str] = field(default_factory=list)
    metrics: dict[str, Any] = field(default_factory=dict)
    outputs: dict[str, str] = field(default_factory=dict)
    output_truncated: set[str] = field(default_factory=set)
    ended: bool = False
    end_payload: dict[str, Any] | None = None
    panic_payload: dict[str, Any] | None = None
    failure_class: str | None = None

    @property
    def ok(self) -> bool:
        if self.errors or self.failure_class:
            return False
        if self.failed:
            return False
        if self.selected_required and not self.selected_required.issubset(set(self.passed)):
            return False
        return True


class TestChanParser:
    """Incremental line-oriented parser for OS01EV v2 streams."""

    def __init__(self) -> None:
        self._buf = bytearray()
        self._last_seq: int | None = None
        self.result = TestChanResult()

    def feed(self, chunk: bytes) -> list[V2Event]:
        emitted: list[V2Event] = []
        self._buf.extend(chunk)
        while True:
            idx = self._buf.find(b"\n")
            if idx < 0:
                break
            line = bytes(self._buf[:idx])
            del self._buf[: idx + 1]
            if line.endswith(b"\r"):
                line = line[:-1]
            if not line:
                continue
            ev = self._parse_line(line)
            if ev is not None:
                emitted.append(ev)
        return emitted

    def finish(self) -> TestChanResult:
        if self._buf:
            tail = bytes(self._buf).rstrip(b"\r")
            self._buf.clear()
            if tail:
                self._parse_line(tail)
        self._finalize_semantics()
        return self.result

    def _parse_line(self, line: bytes) -> V2Event | None:
        if not line.startswith(b"@OS01EV"):
            # Ignore non-protocol chatter (e.g. stray debug bytes).
            return None
        m = _FRAME_RE.match(line)
        if not m:
            self.result.errors.append(
                ParseError("malformed", "invalid OS01EV v2 frame syntax", line)
            )
            self.result.failure_class = "transport_corruption"
            return None

        seq = int(m.group(1))
        want_crc = int(m.group(2), 16)
        raw_json = m.group(3)
        got_crc = crc16_ccitt_false(raw_json)
        if got_crc != want_crc:
            self.result.errors.append(
                ParseError(
                    "crc_mismatch",
                    f"seq={seq} expected crc={want_crc:04x} got={got_crc:04x}",
                    line,
                    seq=seq,
                )
            )
            self.result.failure_class = "transport_corruption"
            return None

        if self._last_seq is not None and seq != self._last_seq + 1:
            self.result.errors.append(
                ParseError(
                    "seq_gap",
                    f"expected seq={self._last_seq + 1} got={seq}",
                    line,
                    seq=seq,
                )
            )
            self.result.failure_class = "transport_corruption"
        self._last_seq = seq

        try:
            payload = json.loads(raw_json.decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError) as exc:
            self.result.errors.append(
                ParseError("invalid_json", str(exc), line, seq=seq)
            )
            self.result.failure_class = "transport_corruption"
            return None

        if not isinstance(payload, dict):
            self.result.errors.append(
                ParseError("invalid_json", "payload must be a JSON object", line, seq=seq)
            )
            self.result.failure_class = "transport_corruption"
            return None

        ev = V2Event(seq=seq, crc=got_crc, payload=payload, raw_line=line)
        self.result.events.append(ev)
        self._apply_event(payload)
        return ev

    def _apply_event(self, payload: dict[str, Any]) -> None:
        ev_type = payload.get("ev") or payload.get("type")
        if ev_type == "start":
            if isinstance(payload.get("suite"), str):
                self.result.suite = payload["suite"]
        elif ev_type == "select":
            cid = payload.get("id") or payload.get("case")
            if isinstance(cid, str):
                req = payload.get("req", True)
                if req is True or req == 1:
                    self.result.selected_required.add(cid)
                else:
                    self.result.selected_optional.add(cid)
        elif ev_type == "output":
            cid = payload.get("id") or payload.get("case")
            data = payload.get("data")
            if isinstance(cid, str) and isinstance(data, str):
                self.result.outputs[cid] = self.result.outputs.get(cid, "") + data
                if payload.get("truncated"):
                    self.result.output_truncated.add(cid)
        elif ev_type == "pass":
            cid = payload.get("id") or payload.get("case")
            if isinstance(cid, str):
                self.result.passed.append(cid)
        elif ev_type == "fail":
            cid = payload.get("id") or payload.get("case")
            if isinstance(cid, str):
                self.result.failed.append(cid)
        elif ev_type == "skip":
            cid = payload.get("id") or payload.get("case")
            if isinstance(cid, str):
                self.result.skipped.append(cid)
        elif ev_type == "metric":
            key = payload.get("k") or payload.get("key") or payload.get("name") or payload.get("id")
            if isinstance(key, str):
                if "v" in payload or "val" in payload:
                    self.result.metrics[key] = payload.get("v", payload.get("val"))
                else:
                    self.result.metrics[key] = {
                        k: v for k, v in payload.items()
                        if k not in ("ev", "type", "k", "key", "name", "id")
                    }
        elif ev_type == "panic":
            self.result.panic_payload = payload
            self.result.failure_class = "guest_panic"
        elif ev_type == "end":
            self.result.ended = True
            self.result.end_payload = payload

    def _finalize_semantics(self) -> None:
        if self.result.failure_class is not None:
            return
        if self.result.selected_required:
            seen_ok = set(self.result.passed)
            missing = self.result.selected_required - seen_ok
            if missing and not self.result.failed:
                self.result.failure_class = "missing_required"


class TestChanReader:
    """Incremental file tail reader over a QEMU -chardev file log."""

    def __init__(self, path: str | Path) -> None:
        self.path = Path(path)
        self._offset = 0
        self.parser = TestChanParser()

    def poll(self) -> list[V2Event]:
        if not self.path.exists():
            return []
        with self.path.open("rb") as f:
            f.seek(self._offset)
            data = f.read()
            if not data:
                return []
            self._offset += len(data)
        return self.parser.feed(data)

    def finish(self) -> TestChanResult:
        self.poll()
        return self.parser.finish()

    @property
    def result(self) -> TestChanResult:
        return self.parser.result

    def get_metric(self, key: str, default: Any = None) -> Any:
        return self.parser.result.metrics.get(key, default)

    def get_output(self, step_id: str, default: str = "") -> str:
        return self.parser.result.outputs.get(step_id, default)


def parse_testchan_bytes(data: bytes) -> TestChanResult:
    p = TestChanParser()
    p.feed(data)
    return p.finish()


def parse_testchan_file(path: str | Path) -> TestChanResult:
    return TestChanReader(path).finish()
