#!/usr/bin/env python3
"""Validate an OS01 /proc/trace snapshot and pass it through to Perfetto.

usage: trace_to_perfetto.py INPUT OUTPUT

The kernel formats every CPU's per-CPU event ring into one Chrome Trace
JSON document (kernel/trace/export.c).  This script refuses anything it
cannot vouch for — it never repairs — and copies the original bytes to
OUTPUT only after the whole input validated, so what Perfetto imports is
exactly what the kernel produced.

Exit status: 0 valid and copied, 1 invalid input, 2 usage or I/O error.
"""

from __future__ import annotations

import json
import os
import sys
import tempfile
from decimal import Decimal

U64_MAX = 2**64 - 1
SLOTS = 256
VERSION = 1
EVENT_NAMES = {
    1: "sched_switch",
    2: "irq",
    3: "tlb_ipi",
    4: "futex_wait",
    5: "futex_wake",
    6: "wm_frame",
}
META_KEYS = {"name", "ph", "pid", "tid", "args"}
META_ARGS_KEYS = {"name", "version", "head", "overwritten", "missed", "saturated"}
EVENT_KEYS = {"name", "cat", "ph", "s", "pid", "tid", "ts", "args"}
EVENT_ARGS_KEYS = {"timestamp", "cpu", "event_id", "seq", "arg0", "arg1"}


class TraceError(ValueError):
    """The snapshot is not a trace this script will vouch for."""


def _no_duplicate_keys(pairs):
    obj = {}
    for key, value in pairs:
        if key in obj:
            raise TraceError(f"duplicate key {key!r}")
        obj[key] = value
    return obj


def _reject_constant(name):
    raise TraceError(f"{name} is not a valid number")


def _is_int(value):
    return type(value) is int


def _u64_string(value, what):
    # Every u64 the kernel recorded travels as an unsigned decimal string:
    # that is the lossless form.  Canonical digits only.
    if not isinstance(value, str) or not value.isdigit() or (
        len(value) > 1 and value[0] == "0"
    ):
        raise TraceError(f"{what} must be a decimal string, got {value!r}")
    number = int(value)
    if number > U64_MAX:
        raise TraceError(f"{what} exceeds 2^64-1: {value}")
    return number


def _exact_keys(obj, keys, what):
    if not isinstance(obj, dict):
        raise TraceError(f"{what} must be an object")
    got = set(obj)
    if got != keys:
        missing = sorted(keys - got)
        extra = sorted(got - keys)
        raise TraceError(f"{what} keys mismatch: missing={missing} unexpected={extra}")


def _check_metadata(element, cpu):
    what = f"CPU {cpu} metadata"
    _exact_keys(element, META_KEYS, what)
    if element["name"] != "thread_name" or element["ph"] != "M":
        raise TraceError(f"{what}: expected a thread_name metadata record")
    if not _is_int(element["pid"]) or element["pid"] != 1:
        raise TraceError(f"{what}: pid must be the number 1 (the tracing process)")
    if not _is_int(element["tid"]) or element["tid"] != cpu + 1:
        raise TraceError(f"{what}: tid must be cpu + 1 = {cpu + 1}")
    args = element["args"]
    _exact_keys(args, META_ARGS_KEYS, f"{what} args")
    if args["name"] != f"CPU {cpu}":
        raise TraceError(f"{what}: track name must be 'CPU {cpu}'")
    if not _is_int(args["version"]) or args["version"] != VERSION:
        raise TraceError(f"{what}: version must be {VERSION}")
    head = _u64_string(args["head"], f"{what} head")
    overwritten = _u64_string(args["overwritten"], f"{what} overwritten")
    missed = _u64_string(args["missed"], f"{what} missed")
    if type(args["saturated"]) is not bool:
        raise TraceError(f"{what}: saturated must be a boolean")
    if args["saturated"] != (head == U64_MAX):
        raise TraceError(f"{what}: saturated must hold exactly when head is 2^64-1")
    return head, overwritten, missed


def _check_event(element, cpu):
    what = f"CPU {cpu} event"
    _exact_keys(element, EVENT_KEYS, what)
    if element["cat"] != "os01" or element["ph"] != "i" or element["s"] != "t":
        raise TraceError(f"{what}: expected an os01 instant event on the thread track")
    if not _is_int(element["pid"]) or element["pid"] != 1:
        raise TraceError(f"{what}: pid must be the number 1")
    if not _is_int(element["tid"]) or element["tid"] != cpu + 1:
        raise TraceError(f"{what}: tid does not match its CPU track")
    ts = element["ts"]
    if type(ts) is not Decimal:
        raise TraceError(f"{what}: ts must be a JSON number")
    if ts.as_tuple().exponent != -3:
        raise TraceError(f"{what}: ts {ts} must carry exactly three fractional digits")
    args = element["args"]
    _exact_keys(args, EVENT_ARGS_KEYS, f"{what} args")
    if not _is_int(args["cpu"]) or args["cpu"] != cpu:
        raise TraceError(f"{what}: args.cpu does not match the track it is listed on")
    event_id = args["event_id"]
    if not _is_int(event_id) or event_id not in EVENT_NAMES:
        raise TraceError(f"{what}: unknown event_id {event_id!r}")
    if element["name"] != EVENT_NAMES[event_id]:
        raise TraceError(f"{what}: name {element['name']!r} does not match event_id {event_id}")
    timestamp = _u64_string(args["timestamp"], f"{what} timestamp")
    # ts is micro seconds as ns / 1000 with a three-digit remainder; check
    # it against the raw nanoseconds in exact decimal, never in binary float.
    if ts * 1000 != Decimal(timestamp):
        raise TraceError(f"{what}: ts {ts} does not equal timestamp {timestamp} ns")
    seq = _u64_string(args["seq"], f"{what} seq")
    _u64_string(args["arg0"], f"{what} arg0")
    _u64_string(args["arg1"], f"{what} arg1")
    return seq


def validate(raw: bytes) -> dict:
    """Return the parsed document when raw is a genuine snapshot, else
    raise TraceError (a ValueError)."""
    if not isinstance(raw, (bytes, bytearray)):
        raise TraceError("input must be bytes")
    try:
        text = bytes(raw).decode("utf-8")
    except UnicodeDecodeError as exc:
        raise TraceError(f"not valid UTF-8: {exc}") from None
    try:
        doc = json.loads(text, object_pairs_hook=_no_duplicate_keys,
                         parse_float=Decimal, parse_constant=_reject_constant)
    except TraceError:
        raise
    except ValueError as exc:
        raise TraceError(f"not valid JSON (truncated or malformed): {exc}") from None

    if not isinstance(doc, dict) or set(doc) != {"traceEvents"}:
        raise TraceError("top level must be an object with exactly a 'traceEvents' key")
    elements = doc["traceEvents"]
    if not isinstance(elements, list) or not elements:
        raise TraceError("'traceEvents' must be a non-empty array")

    # CPUs in ascending order: each CPU's metadata, then its events in seq
    # order, nothing interleaved.
    cpu = 0
    index = 0
    while index < len(elements):
        head, overwritten, missed = _check_metadata(elements[index], cpu)
        index += 1
        accepted = 0
        previous_seq = None
        first_seq = max(0, head - SLOTS) + 1
        while index < len(elements) and isinstance(elements[index], dict) and "cat" in elements[index]:
            seq = _check_event(elements[index], cpu)
            if seq < first_seq or seq > head:
                raise TraceError(
                    f"CPU {cpu}: seq {seq} is outside the live window [{first_seq}, {head}]")
            if previous_seq is not None and seq <= previous_seq:
                raise TraceError(f"CPU {cpu}: seq {seq} is out of order after {previous_seq}")
            previous_seq = seq
            accepted += 1
            index += 1
        if overwritten != max(0, head - SLOTS):
            raise TraceError(f"CPU {cpu}: overwritten {overwritten} != max(0, head - {SLOTS})")
        if accepted + missed != min(head, SLOTS):
            raise TraceError(
                f"CPU {cpu}: accepted {accepted} + missed {missed} != min(head, {SLOTS})")
        cpu += 1

    return doc


def _read(path):
    with open(path, "rb") as handle:
        return handle.read()


def _write_atomic(path, raw):
    # Write beside the target and rename, so a reader never sees a partial
    # file and a failure leaves nothing behind under the target name.
    directory = os.path.dirname(os.path.abspath(path)) or "."
    fd, tmp = tempfile.mkstemp(prefix=".trace_to_perfetto.", suffix=".tmp", dir=directory)
    try:
        with os.fdopen(fd, "wb") as handle:
            handle.write(raw)
        os.replace(tmp, path)
    except BaseException:
        try:
            os.unlink(tmp)
        except OSError:
            pass
        raise


def main(argv):
    if len(argv) != 3:
        print("usage: trace_to_perfetto.py INPUT OUTPUT", file=sys.stderr)
        return 2
    source, target = argv[1], argv[2]
    try:
        raw = _read(source)
    except OSError as exc:
        print(f"trace_to_perfetto: cannot read {source}: {exc}", file=sys.stderr)
        return 2
    try:
        validate(raw)
    except ValueError as exc:
        print(f"trace_to_perfetto: {source}: invalid trace: {exc}", file=sys.stderr)
        return 1
    try:
        _write_atomic(target, raw)
    except OSError as exc:
        print(f"trace_to_perfetto: cannot write {target}: {exc}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
