"""Unit tests for qemutests.harness.proto_v2."""
from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from qemutests.harness.proto_v2 import (
    MAX_PAYLOAD,
    TestChanParser,
    TestChanReader,
    crc16_ccitt_false,
    format_v2_frame,
    parse_testchan_bytes,
    parse_testchan_file,
)

TEST_MANIFEST = {
    "id": "test_proto_v2",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["test_framework.proto_v2.framing"],
}


class TestProtoV2(unittest.TestCase):
    def test_crc16_standard_vector(self) -> None:
        self.assertEqual(crc16_ccitt_false(b"123456789"), 0x29B1)

    def test_valid_stream_and_chunked_feed(self) -> None:
        stream = b"".join(
            [
                b"noise before protocol\n",
                format_v2_frame(0, {"ev": "start", "suite": "systest"}),
                format_v2_frame(1, {"ev": "select", "id": "cow_fork", "req": True}),
                format_v2_frame(2, {"ev": "pass", "id": "cow_fork"}),
                format_v2_frame(3, {"ev": "metric", "k": "boot_ms", "v": 42}),
                format_v2_frame(4, {"ev": "end", "ok": True}),
            ]
        )
        p = TestChanParser()
        for i in range(0, len(stream), 7):
            p.feed(stream[i : i + 7])
        res = p.finish()
        self.assertTrue(res.ok)
        self.assertEqual(res.suite, "systest")
        self.assertEqual(res.passed, ["cow_fork"])
        self.assertEqual(res.metrics["boot_ms"], 42)
        self.assertTrue(res.ended)
        self.assertEqual(len(res.errors), 0)

    def test_output_chunk_reassembly_and_interactive_events(self) -> None:
        stream = b"".join(
            [
                format_v2_frame(0, {"ev": "start", "suite": "interactive"}),
                format_v2_frame(1, {"ev": "ready", "id": "interactive", "mode": "interactive"}),
                format_v2_frame(2, {"ev": "begin", "id": "pci"}),
                format_v2_frame(3, {"ev": "output", "id": "pci", "stream": "stdout", "chunk": 0, "data": "00:01.0 Host bridge\n"}),
                format_v2_frame(4, {"ev": "output", "id": "pci", "stream": "stdout", "chunk": 1, "data": "Region 0: Memory at 0xfebc0000\n", "truncated": True}),
                format_v2_frame(5, {"ev": "pass", "id": "pci"}),
                format_v2_frame(6, {"ev": "spawned", "id": "wm", "pid": 17}),
                format_v2_frame(7, {"ev": "killed", "id": "wm", "rc": 0}),
                format_v2_frame(8, {"ev": "end", "id": "interactive", "rc": 0}),
            ]
        )
        res = parse_testchan_bytes(stream)
        self.assertTrue(res.ok)
        self.assertEqual(
            res.outputs["pci"],
            "00:01.0 Host bridge\nRegion 0: Memory at 0xfebc0000\n",
        )
        self.assertIn("pci", res.output_truncated)
        self.assertEqual(res.passed, ["pci"])
        self.assertTrue(res.ended)

    def test_crc_mismatch_sets_corruption(self) -> None:
        bad = b'@OS01EV v=2 seq=0 crc=0000 {"ev":"start"}\n'
        res = parse_testchan_bytes(bad)
        self.assertFalse(res.ok)
        self.assertEqual(res.failure_class, "transport_corruption")
        self.assertEqual(res.errors[0].kind, "crc_mismatch")

    def test_seq_gap_detected(self) -> None:
        stream = format_v2_frame(0, {"ev": "start"}) + format_v2_frame(2, {"ev": "end"})
        res = parse_testchan_bytes(stream)
        self.assertFalse(res.ok)
        self.assertEqual(res.failure_class, "transport_corruption")
        self.assertEqual(res.errors[0].kind, "seq_gap")

    def test_malformed_and_invalid_json(self) -> None:
        res = parse_testchan_bytes(b"@OS01EV garbage line\n")
        self.assertFalse(res.ok)
        self.assertEqual(res.errors[0].kind, "malformed")

        bad_json = format_v2_frame(0, b"{not json}")
        res2 = parse_testchan_bytes(bad_json)
        self.assertFalse(res2.ok)
        self.assertEqual(res2.errors[0].kind, "invalid_json")

    def test_missing_required_and_panic(self) -> None:
        stream = format_v2_frame(0, {"ev": "select", "id": "req_case", "req": True})
        res = parse_testchan_bytes(stream)
        self.assertFalse(res.ok)
        self.assertEqual(res.failure_class, "missing_required")

        panic_stream = format_v2_frame(0, {"ev": "panic", "msg": "boom"})
        res_p = parse_testchan_bytes(panic_stream)
        self.assertFalse(res_p.ok)
        self.assertEqual(res_p.failure_class, "guest_panic")
        self.assertEqual(res_p.panic_payload["msg"], "boom")

    def test_format_limits(self) -> None:
        with self.assertRaises(ValueError):
            format_v2_frame(0, b"{" + b"a" * MAX_PAYLOAD + b"}")
        with self.assertRaises(ValueError):
            format_v2_frame(0, b'{"a":"\n"}')

    def test_reader_incremental_file(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            log = Path(td) / "testchan.log"
            reader = TestChanReader(log)
            self.assertEqual(reader.poll(), [])
            log.write_bytes(format_v2_frame(0, {"ev": "metric", "k": "fps", "v": 60}))
            evs = reader.poll()
            self.assertEqual(len(evs), 1)
            self.assertEqual(reader.get_metric("fps"), 60)
            with log.open("ab") as f:
                f.write(format_v2_frame(1, {"ev": "output", "id": "s1", "stream": "stdout", "chunk": 0, "data": "hello\n"}))
                f.write(format_v2_frame(2, {"ev": "end"}))
            res = reader.finish()
            self.assertTrue(res.ok)
            self.assertEqual(reader.get_output("s1"), "hello\n")
            self.assertEqual(len(res.events), 3)
            self.assertTrue(parse_testchan_file(log).ok)

    def test_metric_id_structured_payload(self) -> None:
        stream = format_v2_frame(
            0,
            {"ev": "metric", "id": "wm.loop_wakes", "wakes": 17, "clients": 2, "windows": 1},
        ) + format_v2_frame(1, {"ev": "end"})
        res = parse_testchan_bytes(stream)
        self.assertTrue(res.ok)
        self.assertEqual(
            res.metrics.get("wm.loop_wakes"),
            {"wakes": 17, "clients": 2, "windows": 1},
        )


if __name__ == "__main__":
    unittest.main()
