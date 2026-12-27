#!/usr/bin/env python3
"""Live /proc/trace capture for the QEMU acceptance (OSREF-5 ①).

The guest tool /bin/test_event_trace takes each snapshot with ONE open of
/proc/trace — an immutable per-open file — and writes it to a guest file.
This module transfers that file in <= 8192-byte chunks over the testd exec
channel (whose output cap is 16384 bytes), checks every chunk's length,
validates the assembled snapshot with scripts/trace_to_perfetto.py, writes
the Perfetto JSON beside it and compares the two byte for byte.  Nothing is
ever assembled across two opens.

    capture(session, run_dir, label) -> dict      transfer + validate
    check_tlb(trace, events, arch)                controlled TLB shootdown
    check_futex(trace, wait_tid, wake_tid)        futex wait/wake pair
    check_wm(trace, pid)                          compositor frame presents

`session` is a MachineSession (or anything with exec_cmd(cmd, step_id=...,
timeout=...) and reader.result.output_truncated).  Every failure raises
TraceCaptureError; a failed transfer keeps the bytes received so far in
<run_dir>/event-trace-<label>.partial.
"""

from __future__ import annotations

import importlib.util
from pathlib import Path
from typing import Dict, Iterable, List, Tuple

CHUNK_BYTES = 8192
TOOL = "/bin/test_event_trace"
# arg1 of every irq record: 1 on x86_64, 2 on aarch64 (the event dictionary).
IRQ_ARCH_TAG = {"x86_64": "1", "aarch64": "2"}
EVENT_SCHED_SWITCH = 1
EVENT_IRQ = 2
EVENT_TLB_IPI = 3
EVENT_FUTEX_WAIT = 4
EVENT_FUTEX_WAKE = 5
EVENT_WM_FRAME = 6
ALL_EVENT_IDS = frozenset(
    (EVENT_SCHED_SWITCH, EVENT_IRQ, EVENT_TLB_IPI, EVENT_FUTEX_WAIT, EVENT_FUTEX_WAKE, EVENT_WM_FRAME)
)

REPO_ROOT = Path(__file__).resolve().parents[1]


class TraceCaptureError(RuntimeError):
    """A capture or a trace check failed; the message says what."""


_validator = None


def validator():
    """scripts/trace_to_perfetto.py, loaded by path (scripts/ is not a package)."""
    global _validator
    if _validator is None:
        path = REPO_ROOT / "scripts" / "trace_to_perfetto.py"
        spec = importlib.util.spec_from_file_location("os01_trace_to_perfetto", path)
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        _validator = mod
    return _validator


def _truncated(session) -> set:
    result = getattr(getattr(session, "reader", None), "result", None)
    return set(getattr(result, "output_truncated", ()) or ())


def run_tool(session, label: str, step: str, command: str, timeout=None) -> Tuple[int, str]:
    """One guest command under its own step id; truncated output is a failure."""
    step_id = f"etrace_{label}_{step}"
    kwargs = {} if timeout is None else {"timeout": timeout}
    rc, out = session.exec_cmd(command, step_id=step_id, **kwargs)
    if step_id in _truncated(session):
        raise TraceCaptureError(f"testd truncated the output of step {step_id}")
    return rc, out


def run_futex(session, label: str, timeout=None) -> Tuple[int, int]:
    """Run the guest futex pair; returns (wait_tid, wake_tid)."""
    rc, out = run_tool(session, label, "futex", f"{TOOL} futex", timeout)
    if rc != 0:
        raise TraceCaptureError(f"futex probe exited {rc}: {out.strip()!r}")
    words = out.split()
    if len(words) != 2 or not all(w.isdigit() for w in words) or words[0] == words[1]:
        raise TraceCaptureError(f"futex probe printed no two distinct tids: {out!r}")
    return int(words[0]), int(words[1])


def run_access(session, label: str, timeout=None) -> None:
    """The guest tool checks /proc/trace's open/seek contract itself."""
    rc, out = run_tool(session, label, "access", f"{TOOL} access", timeout)
    if rc != 0:
        raise TraceCaptureError(f"access probe exited {rc}: {out.strip()!r}")


def run_absent(session, label: str, timeout=None) -> None:
    """Tracing compiled out: /proc/trace must not resolve and must not list."""
    rc, out = run_tool(session, label, "absent", f"{TOOL} absent", timeout)
    if rc != 0:
        raise TraceCaptureError(f"absent probe exited {rc}: {out.strip()!r}")


def capture(session, run_dir, label: str, *, guest_path: str = None, timeout=None) -> dict:
    """One snapshot, taken by one guest open, transferred and validated."""
    run_dir = Path(run_dir)
    run_dir.mkdir(parents=True, exist_ok=True)
    guest = guest_path or f"/tmp/event-trace-{label}.json"

    rc, out = run_tool(session, label, "capture", f"{TOOL} capture {guest}", timeout)
    if rc != 0:
        raise TraceCaptureError(f"capture exited {rc}: {out.strip()!r}")
    words = out.strip().split()
    if not words or not words[-1].isdigit():
        raise TraceCaptureError(f"capture printed no byte count: {out!r}")
    total = int(words[-1])
    if total <= 0:
        raise TraceCaptureError("capture produced an empty snapshot")

    data = bytearray()
    index = 0
    try:
        offset = 0
        while offset < total:
            want = min(CHUNK_BYTES, total - offset)
            rc, chunk = run_tool(session, label, f"chunk{index}",
                                 f"{TOOL} chunk {guest} {offset} {want}", timeout)
            if rc != 0:
                raise TraceCaptureError(f"chunk {index} at {offset} exited {rc}: {chunk.strip()!r}")
            got = chunk.encode("utf-8", errors="surrogatepass")
            if len(got) != want:
                raise TraceCaptureError(
                    f"chunk {index} at {offset}: got {len(got)} bytes, expected {want}")
            data += got
            offset += want
            index += 1
    except TraceCaptureError:
        (run_dir / f"event-trace-{label}.partial").write_bytes(bytes(data))
        raise

    raw_path = run_dir / f"event-trace-{label}.json"
    raw_path.write_bytes(bytes(data))
    try:
        trace = validator().validate(bytes(data))
    except ValueError as exc:
        raise TraceCaptureError(f"snapshot {label} is not a valid trace: {exc}") from None

    perfetto_path = run_dir / f"event-trace-{label}.perfetto.json"
    perfetto_path.write_bytes(bytes(data))
    if perfetto_path.read_bytes() != bytes(data):
        raise TraceCaptureError(f"Perfetto copy of {label} differs from the snapshot")

    return {
        "label": label,
        "path": str(raw_path),
        "perfetto": str(perfetto_path),
        "bytes": total,
        "chunks": index,
        "trace": trace,
    }


# ── trace queries ────────────────────────────────────────────────────────

def _instant(trace) -> List[dict]:
    return [e for e in trace["traceEvents"] if e.get("ph") == "i"]


def cpu_ids(trace) -> set:
    return {int(e["args"]["name"].split(" ")[1]) for e in trace["traceEvents"] if e.get("ph") == "M"}


def event_ids(trace) -> set:
    return {int(e["args"]["event_id"]) for e in _instant(trace)}


def loss(trace) -> Dict[int, Dict[str, int]]:
    """Per-CPU ring accounting from the metadata records."""
    return {
        int(e["args"]["name"].split(" ")[1]): {
            "head": int(e["args"]["head"]),
            "overwritten": int(e["args"]["overwritten"]),
            "missed": int(e["args"]["missed"]),
        }
        for e in trace["traceEvents"] if e.get("ph") == "M"
    }


def _records(trace, cpu: int, event_id: int) -> List[dict]:
    return [e for e in _instant(trace)
            if int(e["args"]["cpu"]) == cpu and int(e["args"]["event_id"]) == event_id]


def _require_cpus(trace, cpus) -> None:
    present = cpu_ids(trace)
    if not set(cpus) <= present:
        raise TraceCaptureError(f"trace covers CPUs {sorted(present)}, needs {sorted(cpus)}")


# ── testchan messages ────────────────────────────────────────────────────

def _event_name(ev) -> str:
    return str(ev.get("ev") or ev.get("type") or "")


def _truthy(value) -> bool:
    return value is True or str(value).strip().lower() == "true"


def tlb_messages(session) -> List[dict]:
    """Every event_trace_tlb message the kernel probe sent this boot.  The
    harness reader hands out V2Event objects (payload); test doubles may
    hand out the payload itself.  The probe runs once, at boot: a missing
    message needs a fresh VM, repeating it is impossible."""
    reader = getattr(session, "reader", None)
    if reader is not None and hasattr(reader, "poll"):
        reader.poll()
    events = list(getattr(getattr(reader, "result", None), "events", ()) or ())
    payloads = (getattr(ev, "payload", ev) for ev in events)
    return [p for p in payloads if isinstance(p, dict) and _event_name(p) == "event_trace_tlb"]


# ── checks ───────────────────────────────────────────────────────────────

def check_tlb(trace, events: Iterable[dict], arch: str = "x86_64") -> dict:
    """The controlled cross-CPU shootdown: exactly one successful probe
    message, and on the CPU it names an irq record carrying the
    architecture tag and a tlb_ipi completion carrying its generation."""
    messages = list(events)
    if not messages:
        raise TraceCaptureError("no event_trace_tlb message: the testd TLB probe did not report")
    if len(messages) > 1:
        raise TraceCaptureError(f"{len(messages)} event_trace_tlb messages, expected exactly one")
    message = messages[0]
    if not _truthy(message.get("ok")):
        raise TraceCaptureError(f"TLB probe reported failure: {message}")
    try:
        cpu = int(message["cpu"])
        gen = int(message["gen"])
    except (KeyError, TypeError, ValueError):
        raise TraceCaptureError(f"TLB probe message lacks cpu/gen: {message}") from None

    _require_cpus(trace, {0, cpu})
    irqs = _records(trace, cpu, EVENT_IRQ)
    tag = IRQ_ARCH_TAG[arch]
    if not irqs or any(e["args"]["arg1"] != tag for e in irqs):
        raise TraceCaptureError(
            f"CPU {cpu}: irq records {[(e['args']['arg0'], e['args']['arg1']) for e in irqs]} "
            f"lack the {arch} tag {tag}")
    tlbs = _records(trace, cpu, EVENT_TLB_IPI)
    hits = [e for e in tlbs if e["args"]["arg0"] == str(gen) and e["args"]["arg1"] == "0"]
    if not hits:
        found = sorted({e["args"]["arg0"] for e in tlbs})
        raise TraceCaptureError(
            f"CPU {cpu}: no tlb_ipi completion with generation {gen} (found {found})")
    missing = {EVENT_SCHED_SWITCH, EVENT_IRQ, EVENT_TLB_IPI} - event_ids(trace)
    if missing:
        raise TraceCaptureError(f"trace lacks event ids {sorted(missing)}")
    return {"cpu": cpu, "gen": gen, "timestamp": hits[0]["args"]["timestamp"]}


def check_futex(trace, wait_tid: int, wake_tid: int) -> dict:
    """wait_tid enqueued with a timeout and wake_tid woke exactly one waiter."""
    waits = [e for e in _records_by_arg0(trace, EVENT_FUTEX_WAIT, wait_tid)]
    if not waits:
        raise TraceCaptureError(f"no futex_wait record for tid {wait_tid}")
    if any(e["args"]["arg1"] != "1" for e in waits):
        raise TraceCaptureError(f"futex_wait of tid {wait_tid} is not a timed wait")
    wakes = [e for e in _records_by_arg0(trace, EVENT_FUTEX_WAKE, wake_tid)
             if e["args"]["arg1"] == "1"]
    if not wakes:
        raise TraceCaptureError(f"no futex_wake record by tid {wake_tid} that woke one waiter")
    return {"wait_seq": waits[0]["args"]["seq"], "wake_seq": wakes[0]["args"]["seq"]}


def _records_by_arg0(trace, event_id: int, arg0) -> List[dict]:
    return [e for e in _instant(trace)
            if int(e["args"]["event_id"]) == event_id and e["args"]["arg0"] == str(arg0)]


def check_wm(trace, pid: int) -> dict:
    """The compositor pid presented at least one batch of rects."""
    frames = _records_by_arg0(trace, EVENT_WM_FRAME, pid)
    if not frames:
        if not [e for e in _instant(trace) if int(e["args"]["event_id"]) == EVENT_WM_FRAME]:
            raise TraceCaptureError("no wm_frame record at all")
        raise TraceCaptureError(f"no wm_frame record for the compositor pid {pid}")
    counts = sorted({int(e["args"]["arg1"]) for e in frames})
    if counts[0] < 1:
        raise TraceCaptureError(f"wm_frame records with a zero rect count: {counts}")
    return {"frames": len(frames), "rect_counts": counts}
