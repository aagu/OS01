#!/usr/bin/env python3
"""Unit tests for scripts/trace_to_perfetto.py (OSREF-5 ① /proc/trace).

The kernel exports one Chrome Trace JSON document per open of /proc/trace.
The validator is the only thing standing between that document and Perfetto,
so these tests pin its contract: a well-formed snapshot passes byte for byte,
and every tampered variant — duplicate keys, bad UTF-8, unknown ids, bools
posing as numbers, wrong loss accounting, out-of-window or misordered
records, ts disagreeing with the raw nanoseconds, truncated tails — is
refused without leaving an output file behind.

Samples are built here from scratch; nothing depends on a kernel build.
Run: python3 -m unittest qemutests.test_event_trace
     python3 -m qemutests.test_event_trace --fixture PATH   (check a C snapshot)
"""

from __future__ import annotations

import copy
import importlib.util
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TEST_MANIFEST = {
    "id": "qemutests.test_event_trace",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["trace.percpu.harness"],
}

REPO_ROOT = Path(__file__).resolve().parents[1]
SCRIPT = REPO_ROOT / "scripts" / "trace_to_perfetto.py"

U64_MAX = 2**64 - 1
U64_MAX_DIGITS = str(U64_MAX)
U64_MAX_US = f"{U64_MAX // 1000}.{U64_MAX % 1000:03d}"
EVENT_NAMES = {1: "sched_switch", 2: "irq", 3: "tlb_ipi", 4: "futex_wait",
               5: "futex_wake", 6: "wm_frame"}

# The example from the spec (docs/superpowers/specs/...percpu-events-design.md).
SPEC_SAMPLE = b"""{"traceEvents":[
  {"name":"thread_name","ph":"M","pid":1,"tid":1,"args":{"name":"CPU 0","version":1,"head":"1","overwritten":"0","missed":"0","saturated":false}},
  {"name":"sched_switch","cat":"os01","ph":"i","s":"t","pid":1,"tid":1,"ts":123.456,"args":{"timestamp":"123456","cpu":0,"event_id":1,"seq":"1","arg0":"0","arg1":"42"}}
]}
"""


class Num(str):
    """A JSON number carried verbatim (no float round trip)."""


def ser(x):
    """Serialize dicts/lists the way the kernel does: numbers stay numbers."""
    if isinstance(x, Num):
        return str(x)
    if x is True:
        return "true"
    if x is False:
        return "false"
    if isinstance(x, int):
        return str(x)
    if isinstance(x, str):
        return json.dumps(x, ensure_ascii=False)
    if isinstance(x, list):
        return "[" + ",".join(ser(v) for v in x) + "]"
    if isinstance(x, dict):
        return "{" + ",".join(ser(k) + ":" + ser(v) for k, v in x.items()) + "}"
    raise TypeError(type(x))


def load_validator():
    spec = importlib.util.spec_from_file_location("os01_trace_to_perfetto", SCRIPT)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def parse(raw):
    """JSON text -> objects, every non-integer number kept as Num."""
    return json.loads(raw.decode() if isinstance(raw, bytes) else raw, parse_float=Num)


def meta(cpu, head, overwritten=0, missed=0, saturated=False):
    return {
        "name": "thread_name", "ph": "M", "pid": 1, "tid": cpu + 1,
        "args": {
            "name": f"CPU {cpu}", "version": 1, "head": str(head),
            "overwritten": str(overwritten), "missed": str(missed),
            "saturated": saturated,
        },
    }


def event(cpu, seq, ns, event_id=2, arg0=None, arg1=0):
    return {
        "name": EVENT_NAMES[event_id],
        "cat": "os01", "ph": "i", "s": "t", "pid": 1, "tid": cpu + 1,
        "ts": Num(f"{ns // 1000}.{ns % 1000:03d}"),
        "args": {
            "timestamp": str(ns), "cpu": cpu, "event_id": event_id, "seq": str(seq),
            "arg0": str(seq if arg0 is None else arg0), "arg1": str(arg1),
        },
    }


def dump(elements):
    """One element per line, comma separated, exactly like the exporter."""
    return ('{"traceEvents":[\n' + ",\n".join(ser(e) for e in elements) + "\n]}\n").encode()


def max_sample():
    """Two CPUs: a saturated ring with the largest record, and a full
    window with 44 overwritten and repeated timestamps."""
    cpu0 = [meta(0, U64_MAX, U64_MAX - 256, 255, True),
            event(0, U64_MAX, U64_MAX, 3, 4294967295, 0)]
    cpu1 = [meta(1, 300, 44, 0)]
    for seq in range(45, 301):
        cpu1.append(event(1, seq, 4000000 if seq % 3 == 0 else 4000000 + seq,
                          1 + seq % 6, seq, ~seq & U64_MAX))
    return dump(cpu0 + cpu1)


def reserialize(raw, mutate):
    elements = parse(raw)["traceEvents"]
    mutate(elements)
    return dump(elements)


def run_cli(inp, outp):
    return subprocess.run([sys.executable, str(SCRIPT), str(inp), str(outp)],
                          capture_output=True, text=True)


class ValidatorTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.v = load_validator()

    def test_spec_sample_passes(self):
        doc = self.v.validate(SPEC_SAMPLE)
        self.assertEqual(list(doc), ["traceEvents"])
        self.assertEqual(len(doc["traceEvents"]), 2)
        self.assertEqual(doc["traceEvents"][0]["args"]["head"], "1")

    def test_max_values_two_cpus_repeated_ts_and_gaps_pass(self):
        raw = max_sample()
        doc = self.v.validate(raw)
        m0, e0, m1 = doc["traceEvents"][0], doc["traceEvents"][1], doc["traceEvents"][2]
        self.assertEqual(m0["args"]["saturated"], True)
        self.assertEqual(m0["args"]["overwritten"], str(U64_MAX - 256))
        self.assertEqual(e0["args"]["timestamp"], U64_MAX_DIGITS)
        self.assertEqual(str(e0["ts"]), U64_MAX_US)
        self.assertEqual(m1["args"]["overwritten"], "44")
        self.assertEqual(len(doc["traceEvents"]) - 2, 257)

    def test_empty_cpu_and_zero_head_pass(self):
        raw = dump([meta(0, 0), meta(1, 0)])
        self.v.validate(raw)

    def test_cli_copies_validated_input_byte_for_byte(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "trace.json"
            out = Path(tmp) / "perfetto.json"
            for raw in (SPEC_SAMPLE, max_sample()):
                src.write_bytes(raw)
                res = run_cli(src, out)
                self.assertEqual(res.returncode, 0, res.stderr)
                self.assertEqual(out.read_bytes(), raw)

    def test_tampered_variants_are_rejected_without_output(self):
        good = max_sample()
        spec = parse(SPEC_SAMPLE)["traceEvents"]
        spec_meta, spec_event = spec[0], spec[1]

        def with_event(mutate):
            ev = copy.deepcopy(spec_event)
            mutate(ev)
            return dump([spec_meta, ev])

        def with_meta_arg(mutate):
            el = copy.deepcopy(spec_meta)
            mutate(el["args"])
            return dump([el, spec_event])

        def set_arg(name, value):
            return lambda ev: ev["args"].__setitem__(name, value)

        one_line = ser(spec_event)
        variants = {
            "duplicate top-level key": b'{"traceEvents":[],"traceEvents":[]}',
            "duplicate event key": ('{"traceEvents":[' + one_line.replace('"ph":"i"', '"ph":"i","ph":"i"', 1) + "]}").encode(),
            "non-UTF-8 bytes": SPEC_SAMPLE.replace(b"CPU 0", b"CPU \xff\xfe"),
            "unknown event id": with_event(set_arg("event_id", 7)),
            "id and name mismatch": with_event(lambda ev: ev.__setitem__("name", "wm_frame")),
            "bool as pid": with_event(lambda ev: ev.__setitem__("pid", True)),
            "bool as version": with_meta_arg(lambda a: a.__setitem__("version", True)),
            "bool as cpu": with_event(set_arg("cpu", True)),
            "bool as ts": with_event(lambda ev: ev.__setitem__("ts", True)),
            "NaN ts": with_event(lambda ev: ev.__setitem__("ts", Num("NaN"))),
            "Infinity ts": with_event(lambda ev: ev.__setitem__("ts", Num("Infinity"))),
            "missing missed count": with_meta_arg(lambda a: a.pop("missed")),
            "missing saturated flag": with_meta_arg(lambda a: a.pop("saturated")),
            "wrong loss equation": with_meta_arg(lambda a: a.__setitem__("missed", "1")),
            "wrong overwritten": with_meta_arg(lambda a: a.__setitem__("overwritten", "5")),
            "saturated flag wrong": with_meta_arg(lambda a: a.__setitem__("saturated", True)),
            "record outside the window": reserialize(
                good, lambda els: els[2]["args"].update(seq="1", arg0="1")),
            "records out of order": reserialize(
                good, lambda els: els.__setitem__(slice(3, 5), [els[4], els[3]])),
            "duplicate sequence number": reserialize(
                good, lambda els: els.__setitem__(4, copy.deepcopy(els[3]))),
            "cpus out of order": reserialize(good, lambda els: els.__setitem__(0, meta(1, 300, 44))),
            "event on another cpu track": reserialize(good, lambda els: els[1].__setitem__("tid", 3)),
            "ts disagrees with raw ns": with_event(lambda ev: ev.__setitem__("ts", Num("123.457"))),
            "ts with wrong precision": with_event(lambda ev: ev.__setitem__("ts", Num("123.4560"))),
            "ts as string": with_event(lambda ev: ev.__setitem__("ts", "123.456")),
            "ts as integer": with_event(lambda ev: ev.__setitem__("ts", 123)),
            "negative raw value": with_event(set_arg("arg0", "-1")),
            "raw value above u64": with_event(set_arg("arg0", str(U64_MAX + 1))),
            "raw value with leading zero": with_event(set_arg("seq", "01")),
            "head not a string": with_meta_arg(lambda a: a.__setitem__("head", 1)),
            "wrong track name": with_meta_arg(lambda a: a.__setitem__("name", "CPU 1")),
            "wrong version": with_meta_arg(lambda a: a.__setitem__("version", 2)),
            "unknown field": with_event(lambda ev: ev.__setitem__("extra", 1)),
            "missing field": with_event(lambda ev: ev.pop("cat")),
            "event before any metadata": dump([spec_event, spec_meta]),
            "truncated tail": SPEC_SAMPLE[:-5],
            "truncated mid-record": SPEC_SAMPLE[:-60],
            "empty document": b"",
            "not json": b"hello",
            "top-level array": b"[]",
            "extra top-level key": b'{"traceEvents":[],"other":1}',
            "empty traceEvents": b'{"traceEvents":[]}',
            "trailing garbage": SPEC_SAMPLE + b"}",
        }
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "perfetto.json"
            for label, raw in variants.items():
                with self.subTest(label):
                    if isinstance(raw, str):
                        raw = raw.encode()
                    with self.assertRaises(ValueError):
                        self.v.validate(raw)
                    src = Path(tmp) / "in.json"
                    src.write_bytes(raw)
                    res = run_cli(src, out)
                    self.assertNotEqual(res.returncode, 0, label)
                    self.assertFalse(out.exists(), f"{label}: CLI left an output file")

    def test_cli_rejects_missing_input_without_output(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "perfetto.json"
            res = run_cli(Path(tmp) / "absent.json", out)
            self.assertNotEqual(res.returncode, 0)
            self.assertFalse(out.exists())

    def test_cli_usage_error(self):
        res = subprocess.run([sys.executable, str(SCRIPT)], capture_output=True, text=True)
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("usage", (res.stderr + res.stdout).lower())


# ── real C snapshot check (make test-event-trace-export) ──────────────

def check_fixture(path):
    """Validate a snapshot produced by kernel/trace/export.c and confirm it
    exercises the maximum values, two CPUs, repeated timestamps and gaps.
    Returns the validated document; raises on any shortfall."""
    v = load_validator()
    raw = Path(path).read_bytes()
    doc = v.validate(raw)
    text = raw.decode()
    assert U64_MAX_DIGITS in text, "fixture lacks the maximum u64 values"
    metas = [e for e in doc["traceEvents"] if e.get("ph") == "M"]
    events = [e for e in doc["traceEvents"] if e.get("ph") == "i"]
    assert len(metas) >= 2, "fixture must cover at least two CPUs"
    assert {e["args"]["cpu"] for e in events} >= {0, 1}, "events must span both CPUs"
    assert metas[0]["args"]["saturated"] is True, "CPU 0 must be the saturated ring"
    ts_values = [e["ts"] for e in events if e["args"]["cpu"] == 1]
    assert len(ts_values) != len(set(ts_values)), "fixture must contain equal timestamps"
    assert any(int(m["args"]["overwritten"]) > 0 or int(m["args"]["missed"]) > 0 for m in metas), \
        "fixture must contain a gap (overwritten or missed records)"
    return doc


def main(argv):
    if len(argv) == 3 and argv[1] == "--fixture":
        try:
            doc = check_fixture(argv[2])
        except (ValueError, AssertionError) as exc:
            print(f"test_event_trace: fixture rejected: {exc}", file=sys.stderr)
            return 1
        print(f"test_event_trace: fixture OK ({len(doc['traceEvents'])} elements)")
        return 0
    print("usage: python3 -m qemutests.test_event_trace --fixture PATH", file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
