#!/usr/bin/env python3
"""Harness tests for the isolated QEMU DHCP/DNS fixture and CURL-2 runner."""

from __future__ import annotations

import socket
import struct
import sys
import threading
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

TEST_MANIFEST = {
    "id": "test_curl_dns",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["test_framework.curl_dns.unit"],
}

OUR_MAC = bytes.fromhex("020000000002")
BROADCAST_MAC = b"\xff" * 6
CLIENT_MAC = bytes.fromhex("525400123456")
CLIENT_IP = socket.inet_aton("10.0.2.15")


# ── Independent frame / packet builders (do not trust production code) ──


def ipv4_checksum(data: bytes) -> int:
    if len(data) % 2:
        data += b"\x00"
    total = 0
    for i in range(0, len(data), 2):
        total += (data[i] << 8) | data[i + 1]
    while total >> 16:
        total = (total & 0xFFFF) + (total >> 16)
    return (~total) & 0xFFFF


def udp_checksum(src_ip: bytes, dst_ip: bytes, udp: bytes) -> int:
    pseudo = src_ip + dst_ip + b"\x00" + bytes([17]) + struct.pack("!H", len(udp))
    value = ipv4_checksum(pseudo + udp)
    return value if value != 0 else 0xFFFF


def ethernet(dst: bytes, src: bytes, ethertype: int, payload: bytes) -> bytes:
    return dst + src + struct.pack("!H", ethertype) + payload


def ipv4_udp(
    src_ip: bytes,
    dst_ip: bytes,
    src_port: int,
    dst_port: int,
    payload: bytes,
    *,
    src_mac: bytes = CLIENT_MAC,
    dst_mac: bytes = BROADCAST_MAC,
) -> bytes:
    udp_len = 8 + len(payload)
    udp = struct.pack("!HHHH", src_port, dst_port, udp_len, 0) + payload
    csum = udp_checksum(src_ip, dst_ip, udp)
    udp = struct.pack("!HHHH", src_port, dst_port, udp_len, csum) + payload
    total_len = 20 + len(udp)
    ip = struct.pack(
        "!BBHHHBBH4s4s",
        0x45,
        0,
        total_len,
        0x1234,
        0,
        64,
        17,
        0,
        src_ip,
        dst_ip,
    )
    ip = ip[:10] + struct.pack("!H", ipv4_checksum(ip)) + ip[12:]
    return ethernet(dst_mac, src_mac, 0x0800, ip + udp)


def dhcp_payload(
    op: int,
    xid: int,
    chaddr: bytes,
    options: bytes,
    *,
    ciaddr: bytes = b"\x00\x00\x00\x00",
    yiaddr: bytes = b"\x00\x00\x00\x00",
    siaddr: bytes = b"\x00\x00\x00\x00",
    giaddr: bytes = b"\x00\x00\x00\x00",
    chaddr_full: bytes | None = None,
) -> bytes:
    ch = chaddr_full if chaddr_full is not None else chaddr + b"\x00" * 10
    bootp = struct.pack(
        "!BBBBIHH4s4s4s4s16s64s128s",
        op,
        1,
        6,
        0,
        xid,
        0,
        0,
        ciaddr,
        yiaddr,
        siaddr,
        giaddr,
        ch,
        b"\x00" * 64,
        b"\x00" * 128,
    )
    return bootp + b"\x63\x82\x53\x63" + options


def dhcp_request(xid: int, options: bytes, *, mac: bytes = CLIENT_MAC) -> bytes:
    payload = dhcp_payload(1, xid, mac, options)
    return ipv4_udp(
        b"\x00\x00\x00\x00",
        b"\xff\xff\xff\xff",
        68,
        67,
        payload,
        src_mac=mac,
    )


def arp_request(target_ip: bytes, *, mac: bytes = CLIENT_MAC, ip: bytes = CLIENT_IP) -> bytes:
    arp = struct.pack(
        "!HHBBH6s4s6s4s",
        1,
        0x0800,
        6,
        4,
        1,
        mac,
        ip,
        b"\x00" * 6,
        target_ip,
    )
    return ethernet(BROADCAST_MAC, mac, 0x0806, arp)


def parse_dhcp_options(opts: bytes) -> dict[int, bytes]:
    out: dict[int, bytes] = {}
    i = 0
    while i < len(opts):
        code = opts[i]
        if code == 0:
            i += 1
            continue
        if code == 255:
            break
        if i + 2 > len(opts):
            raise AssertionError("truncated DHCP option")
        length = opts[i + 1]
        out[code] = opts[i + 2 : i + 2 + length]
        i += 2 + length
    return out


def parse_reply(frame_bytes: bytes) -> dict:
    assert len(frame_bytes) >= 14 + 20 + 8
    dst_mac = frame_bytes[0:6]
    src_mac = frame_bytes[6:12]
    ethertype = struct.unpack("!H", frame_bytes[12:14])[0]
    ip = frame_bytes[14:]
    ihl = (ip[0] & 0x0F) * 4
    total = struct.unpack("!H", ip[2:4])[0]
    assert ipv4_checksum(ip[:ihl]) == 0, "bad IPv4 checksum"
    src_ip = ip[12:16]
    dst_ip = ip[16:20]
    udp = ip[ihl:total]
    sport, dport, ulen, ucsum = struct.unpack("!HHHH", udp[:8])
    assert ulen == len(udp), f"UDP length {ulen} != {len(udp)}"
    assert ucsum != 0, "UDP checksum 0 is illegal for generated datagram"
    pseudo = (
        src_ip
        + dst_ip
        + b"\x00"
        + bytes([17])
        + struct.pack("!H", len(udp))
    )
    assert ipv4_checksum(pseudo + udp) == 0, "bad UDP checksum"
    return {
        "dst_mac": dst_mac,
        "src_mac": src_mac,
        "ethertype": ethertype,
        "src_ip": src_ip,
        "dst_ip": dst_ip,
        "sport": sport,
        "dport": dport,
        "payload": udp[8:],
    }


def parse_bootp(payload: bytes) -> dict:
    assert payload[236:240] == b"\x63\x82\x53\x63"
    return {
        "op": payload[0],
        "htype": payload[1],
        "hlen": payload[2],
        "xid": struct.unpack("!I", payload[4:8])[0],
        "ciaddr": payload[12:16],
        "yiaddr": payload[16:20],
        "siaddr": payload[20:24],
        "giaddr": payload[24:28],
        "chaddr": payload[28:44],
        "options": parse_dhcp_options(payload[240:]),
    }


class FrameTests(unittest.TestCase):
    def test_framing(self):
        from qemutests.curl_dns_service import frame, read_frame

        self.assertEqual(frame(b"abc"), b"\x00\x00\x00\x03abc")

        a, b = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
        try:
            first = b"first-frame-payload"
            second = b"second"

            def segmented_writer():
                data = struct.pack("!I", len(first)) + first
                a.sendall(data[:2])
                a.sendall(data[2:4])
                a.sendall(data[4:6])
                a.sendall(data[6:])

            t = threading.Thread(target=segmented_writer)
            t.start()
            self.assertEqual(read_frame(b), first)
            t.join(timeout=5)
            self.assertFalse(t.is_alive())

            a.sendall(
                struct.pack("!I", len(second))
                + second
                + struct.pack("!I", len(first))
                + first
            )
            self.assertEqual(read_frame(b), second)
            self.assertEqual(read_frame(b), first)

            a.shutdown(socket.SHUT_WR)
            self.assertIsNone(read_frame(b))
        finally:
            a.close()
            b.close()

        for header_and_payload, label in (
            (b"\x00\x00", "half header"),
            (struct.pack("!I", 10) + b"abc", "short payload"),
            (struct.pack("!I", 0), "zero length"),
            (struct.pack("!I", 1519), "oversize length"),
        ):
            c, d = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
            try:
                c.sendall(header_and_payload)
                c.shutdown(socket.SHUT_WR)
                with self.subTest(label=label):
                    with self.assertRaises(ValueError):
                        read_frame(d)
            finally:
                c.close()
                d.close()

    def test_checksum_odd_length(self):
        from qemutests.curl_dns_service import checksum

        for data in (b"\x01\x02\x03", b"\xff\xff\xff", b"\x12\x34\x56\x78\x9a"):
            with self.subTest(data=data):
                self.assertEqual(checksum(data), ipv4_checksum(data))
        pseudo_and_udp = (
            socket.inet_aton("10.0.2.20")
            + socket.inet_aton("10.0.2.3")
            + b"\x00\x11\x00\x0b"
            + b"\x00\x35\x00\x35\x00\x0b\x00\x00"
            + b"odd"
        )
        self.assertEqual(checksum(pseudo_and_udp), ipv4_checksum(pseudo_and_udp))


class NetworkTests(unittest.TestCase):
    def setUp(self):
        from qemutests.curl_dns_service import Network

        self.net = Network()

    def test_initial_ack_count(self):
        self.assertEqual(self.net.acks, 0)

    def test_lease_and_arp(self):
        self.assertEqual(self.net.acks, 0)

        # DISCOVER -> OFFER (does not count as an ACK)
        discover = dhcp_request(0x11223344, bytes([53, 1, 1, 255]))
        offer_raw = self.net.handle(discover)
        self.assertIsNotNone(offer_raw)
        self.assertEqual(self.net.acks, 0)
        offer = parse_reply(offer_raw)
        self.assertEqual(offer["ethertype"], 0x0800)
        self.assertEqual(offer["src_mac"], OUR_MAC)
        self.assertEqual(offer["dst_mac"], BROADCAST_MAC)
        self.assertEqual(offer["src_ip"], socket.inet_aton("10.0.2.2"))
        self.assertEqual(offer["dst_ip"], socket.inet_aton("255.255.255.255"))
        self.assertEqual((offer["sport"], offer["dport"]), (67, 68))
        bootp = parse_bootp(offer["payload"])
        self.assertEqual(bootp["op"], 2)
        self.assertEqual(bootp["xid"], 0x11223344)
        self.assertEqual(bootp["chaddr"][:6], CLIENT_MAC)
        self.assertEqual(bootp["yiaddr"], socket.inet_aton("10.0.2.20"))
        opts = bootp["options"]
        self.assertEqual(opts[53], bytes([2]))
        self.assertEqual(opts[54], socket.inet_aton("10.0.2.2"))
        self.assertEqual(opts[3], socket.inet_aton("10.0.2.2"))
        self.assertEqual(opts[1], socket.inet_aton("255.255.255.0"))
        self.assertEqual(opts[6], socket.inet_aton("10.0.2.3"))
        self.assertEqual(struct.unpack("!I", opts[51])[0], 3600)
        self.net.sent()
        self.assertEqual(self.net.acks, 0)

        # REQUEST -> ACK; ack becomes visible only after sent()
        request_opts = bytes([53, 1, 3, 50, 4]) + socket.inet_aton("10.0.2.20") + bytes(
            [54, 4]
        ) + socket.inet_aton("10.0.2.2") + bytes([255])
        ack_raw = self.net.handle(dhcp_request(0x55667788, request_opts))
        self.assertIsNotNone(ack_raw)
        self.assertEqual(self.net.acks, 0)
        ack = parse_reply(ack_raw)
        bootp = parse_bootp(ack["payload"])
        self.assertEqual(bootp["xid"], 0x55667788)
        self.assertEqual(bootp["chaddr"][:6], CLIENT_MAC)
        self.assertEqual(bootp["yiaddr"], socket.inet_aton("10.0.2.20"))
        self.assertEqual(bootp["options"][53], bytes([5]))
        self.assertEqual(bootp["options"][54], socket.inet_aton("10.0.2.2"))
        self.assertEqual(struct.unpack("!I", bootp["options"][51])[0], 3600)
        self.net.sent()
        self.assertEqual(self.net.acks, 1)

        # Repeated REQUEST (another xid / MAC) gets its own consistent ACK
        other_mac = bytes.fromhex("525400abcdef")
        second_opts = bytes([53, 1, 3, 50, 4]) + socket.inet_aton("10.0.2.20") + bytes(
            [54, 4]
        ) + socket.inet_aton("10.0.2.2") + bytes([255])
        repeated_raw = self.net.handle(
            dhcp_request(0x99aabbcc, second_opts, mac=other_mac)
        )
        self.assertIsNotNone(repeated_raw)
        repeated = parse_bootp(parse_reply(repeated_raw)["payload"])
        self.assertEqual(repeated["xid"], 0x99aabbcc)
        self.assertEqual(repeated["chaddr"][:6], other_mac)
        self.assertEqual(repeated["yiaddr"], socket.inet_aton("10.0.2.20"))
        self.net.sent()
        self.assertEqual(self.net.acks, 2)

        # Invalid REQUEST addresses / server identifiers are ignored
        wrong_ip_opts = bytes([53, 1, 3, 50, 4]) + socket.inet_aton("10.0.2.99") + bytes(
            [54, 4]
        ) + socket.inet_aton("10.0.2.2") + bytes([255])
        self.assertIsNone(self.net.handle(dhcp_request(1, wrong_ip_opts)))
        wrong_srv_opts = bytes([53, 1, 3, 50, 4]) + socket.inet_aton("10.0.2.20") + bytes(
            [54, 4]
        ) + socket.inet_aton("10.0.2.99") + bytes([255])
        self.assertIsNone(self.net.handle(dhcp_request(2, wrong_srv_opts)))
        self.assertEqual(self.net.acks, 2)

        # ARP replies for the gateway and DNS service addresses
        for target in ("10.0.2.2", "10.0.2.3"):
            with self.subTest(target=target):
                reply_raw = self.net.handle(arp_request(socket.inet_aton(target)))
                self.assertIsNotNone(reply_raw)
                self.assertEqual(len(reply_raw), 14 + 28)
                self.assertEqual(reply_raw[0:6], CLIENT_MAC)
                self.assertEqual(reply_raw[6:12], OUR_MAC)
                self.assertEqual(struct.unpack("!H", reply_raw[12:14])[0], 0x0806)
                (
                    htype,
                    ptype,
                    hlen,
                    plen,
                    oper,
                    sha,
                    spa,
                    tha,
                    tpa,
                ) = struct.unpack("!HHBBH6s4s6s4s", reply_raw[14:])
                self.assertEqual((htype, ptype, hlen, plen, oper), (1, 0x0800, 6, 4, 2))
                self.assertEqual(sha, OUR_MAC)
                self.assertEqual(spa, socket.inet_aton(target))
                self.assertEqual(tha, CLIENT_MAC)
                self.assertEqual(tpa, CLIENT_IP)

        # Unrelated frames are ignored
        self.assertIsNone(self.net.handle(arp_request(socket.inet_aton("10.0.2.99"))))
        other_arp = ethernet(
            CLIENT_MAC,
            OUR_MAC,
            0x0806,
            struct.pack(
                "!HHBBH6s4s6s4s",
                1,
                0x0800,
                6,
                4,
                2,
                OUR_MAC,
                socket.inet_aton("10.0.2.2"),
                CLIENT_MAC,
                CLIENT_IP,
            ),
        )
        self.assertIsNone(self.net.handle(other_arp))
        self.assertIsNone(self.net.handle(b"\x00" * 14))
        self.assertEqual(self.net.acks, 2)




    def test_dns(self):
        from qemutests.curl_dns_service import DNS_IP, LEASE_IP, OUR_MAC

        self.assertEqual(self.net.queries, [])
        self.assertEqual(self.net.errors, [])

        # A record: web.os01.test -> 10.0.2.2
        payload1, question1 = dns_query_payload("web.os01.test", 0x1234)
        frame1 = ipv4_udp(LEASE_IP, DNS_IP, 40001, 53, payload1)
        reply1 = self.net.handle(frame1)
        self.assertIsNotNone(reply1)
        parsed1 = parse_reply(reply1)
        self.assertEqual(parsed1["src_mac"], OUR_MAC)
        self.assertEqual(parsed1["dst_mac"], CLIENT_MAC)
        self.assertEqual(parsed1["src_ip"], DNS_IP)
        self.assertEqual(parsed1["dst_ip"], LEASE_IP)
        self.assertEqual((parsed1["sport"], parsed1["dport"]), (53, 40001))
        dns1 = parse_dns_payload(parsed1["payload"])
        self.assertEqual(dns1["txid"], 0x1234)
        self.assertTrue(dns1["flags"] & 0x8000)
        self.assertEqual((dns1["flags"] >> 11) & 0xF, 0)
        self.assertTrue(dns1["flags"] & 0x0100)  # RD echoed
        self.assertTrue(dns1["flags"] & 0x0080)  # RA
        self.assertEqual(dns1["flags"] & 0xF, 0)
        self.assertEqual((dns1["qd"], dns1["an"]), (1, 1))
        self.assertEqual(dns1["body"][: len(question1)], question1)
        answer = dns1["body"][len(question1) :]
        self.assertEqual(answer[:2], b"\xc0\x0c")
        self.assertEqual(
            answer[2:], struct.pack("!HHIH", 1, 1, 60, 4) + b"\x0a\x00\x02\x02"
        )
        self.assertEqual(len(self.net.queries), 1)
        self.net.sent()
        self.assertEqual(
            (self.net.queries[0].name, self.net.queries[0].txid, self.net.queries[0].port),
            ("web.os01.test", 0x1234, 40001),
        )
        self.assertEqual(self.net.queries[0].action, "a")

        # NXDOMAIN: missing.os01.test
        payload2, question2 = dns_query_payload("missing.os01.test", 0x5678)
        frame2 = ipv4_udp(LEASE_IP, DNS_IP, 40002, 53, payload2)
        reply2 = self.net.handle(frame2)
        self.assertIsNotNone(reply2)
        parsed2 = parse_reply(reply2)
        self.assertEqual(parsed2["dport"], 40002)
        dns2 = parse_dns_payload(parsed2["payload"])
        self.assertEqual(dns2["txid"], 0x5678)
        self.assertEqual(dns2["flags"] & 0xF, 3)
        self.assertEqual((dns2["qd"], dns2["an"]), (1, 0))
        self.assertEqual(dns2["body"], question2)
        self.net.sent()
        self.assertEqual(self.net.queries[1].action, "nxdomain")
        self.assertEqual(
            (self.net.queries[1].name, self.net.queries[1].txid, self.net.queries[1].port),
            ("missing.os01.test", 0x5678, 40002),
        )

        # Silent: silent.os01.test -> no reply, action drop
        payload3, _question3 = dns_query_payload("silent.os01.test", 0x9abc)
        frame3 = ipv4_udp(LEASE_IP, DNS_IP, 40003, 53, payload3)
        self.assertIsNone(self.net.handle(frame3))
        self.assertEqual(len(self.net.queries), 3)
        self.assertEqual(self.net.queries[2].action, "drop")
        self.assertEqual(
            (self.net.queries[2].name, self.net.queries[2].txid, self.net.queries[2].port),
            ("silent.os01.test", 0x9abc, 40003),
        )
        self.assertEqual(self.net.errors, [])
        self.assertEqual(self.net.acks, 0)

    def test_bad_question(self):
        from qemutests.curl_dns_service import Network

        valid_payload, _ = dns_query_payload("web.os01.test", 1)

        def allow_header(payload: bytes, *, flags: int = 0x0100, qd: int = 1) -> bytes:
            return struct.pack("!HHHHHH", 1, flags, qd, 0, 0, 0) + payload

        cases = {
            "truncated label": ipv4_udp(
                socket.inet_aton("10.0.2.20"),
                socket.inet_aton("10.0.2.3"),
                40000,
                53,
                allow_header(b"\x09web.o\x03", qd=1),
            ),
            "out of bounds length": ipv4_udp(
                socket.inet_aton("10.0.2.20"),
                socket.inet_aton("10.0.2.3"),
                40000,
                53,
                allow_header(b"\x3fabc\x00\x00\x01\x00\x01"),
            ),
            "multiple questions": ipv4_udp(
                socket.inet_aton("10.0.2.20"),
                socket.inet_aton("10.0.2.3"),
                40000,
                53,
                allow_header(
                    encode_name("web.os01.test")
                    + struct.pack("!HH", 1, 1)
                    + encode_name("dup.os01.test")
                    + struct.pack("!HH", 1, 1),
                    qd=2,
                ),
            ),
            "AAAA": dns_query_frame("web.os01.test", 1, 40000, qtype=28),
            "wrong class": dns_query_frame("web.os01.test", 1, 40000, qclass=3),
            "wrong dest port": dns_query_frame("web.os01.test", 1, 40000, dst_port=54),
            "unknown name": dns_query_frame("unknown.os01.test", 1, 40000),
        }
        for label, raw_frame in cases.items():
            with self.subTest(label=label):
                net = Network()
                self.assertIsNone(net.handle(raw_frame))
                self.assertTrue(net.errors, f"{label}: expected an error record")
                self.assertEqual(net.queries, [])

        # Duplicate valid query
        net = Network()
        first = net.handle(dns_query_frame("web.os01.test", 1, 40000))
        self.assertIsNotNone(first)
        net.sent()
        second = net.handle(dns_query_frame("web.os01.test", 2, 40001))
        self.assertIsNone(second)
        self.assertTrue(net.errors)
        self.assertEqual(len(net.queries), 1)
        self.assertEqual(net.queries[0].action, "a")

        # Out-of-order query (missing before web)
        net = Network()
        self.assertIsNone(net.handle(dns_query_frame("missing.os01.test", 1, 40000)))
        self.assertTrue(net.errors)
        self.assertEqual(net.queries, [])

        # Valid payload sanity check
        net = Network()
        self.assertIsNotNone(net.handle(dns_query_frame("web.os01.test", 1, 40000)))


# ── DNS helpers ──────────────────────────────────────────────────────


def encode_name(name: str) -> bytes:
    out = bytearray()
    for label in name.split("."):
        raw = label.encode("ascii")
        out.append(len(raw))
        out += raw
    out.append(0)
    return bytes(out)


def dns_query_payload(
    name: str,
    txid: int,
    *,
    qtype: int = 1,
    qclass: int = 1,
    qdcount: int = 1,
    rd: bool = True,
) -> tuple[bytes, bytes]:
    question = encode_name(name) + struct.pack("!HH", qtype, qclass)
    header = struct.pack(
        "!HHHHHH",
        txid,
        0x0100 if rd else 0,
        qdcount,
        0,
        0,
        0,
    )
    if qdcount > 1:
        payload = header + question + encode_name("dup.os01.test") + struct.pack("!HH", 1, 1)
    else:
        payload = header + question
    return payload, question


def dns_query_frame(
    name: str,
    txid: int,
    src_port: int,
    *,
    src_ip: bytes = socket.inet_aton("10.0.2.20"),
    dst_ip: bytes = socket.inet_aton("10.0.2.3"),
    qtype: int = 1,
    qclass: int = 1,
    dst_port: int = 53,
    qdcount: int = 1,
) -> bytes:
    payload, _ = dns_query_payload(
        name, txid, qtype=qtype, qclass=qclass, qdcount=qdcount
    )
    return ipv4_udp(src_ip, dst_ip, src_port, dst_port, payload)


def parse_dns_payload(payload: bytes) -> dict:
    assert len(payload) >= 12
    txid, flags, qd, an, ns, ar = struct.unpack("!HHHHHH", payload[:12])
    return {
        "txid": txid,
        "flags": flags,
        "qd": qd,
        "an": an,
        "ns": ns,
        "ar": ar,
        "body": payload[12:],
    }


class ServiceTests(unittest.TestCase):
    @staticmethod
    def _connect(port: int) -> socket.socket:
        sock = socket.create_connection(("127.0.0.1", port), timeout=3.0)
        return sock

    def test_drain(self):
        from qemutests.curl_dns_service import DnsService, frame

        svc = DnsService()
        port = svc.start()
        try:
            client = self._connect(port)
            try:
                svc.expect_shutdown()
                client.sendall(
                    frame(
                        dns_query_frame(
                            "web.os01.test", 0x1010, 41000
                        )
                    )
                )
                client.shutdown(socket.SHUT_WR)
                reply = client.recv(4096)
                self.assertTrue(reply)
            finally:
                client.close()
            svc.join(timeout=3.0)
            self.assertEqual(svc.errors, [])
            self.assertEqual([q.name for q in svc.network.queries], ["web.os01.test"])
            self.assertEqual(svc.network.queries[0].action, "a")
            thread = getattr(svc, "_thread", None)
            if thread is not None:
                self.assertFalse(thread.is_alive())
        finally:
            svc.close()

    def test_worker_errors(self):
        import time

        from qemutests.curl_dns_service import DnsService, Network, frame

        # premature EOF without expect_shutdown
        svc = DnsService()
        port = svc.start()
        try:
            client = self._connect(port)
            client.close()
            svc.join(timeout=3.0)
            self.assertTrue(svc.errors)
            thread = getattr(svc, "_thread", None)
            if thread is not None:
                self.assertFalse(thread.is_alive())
        finally:
            svc.close()

        # truncated frame
        svc = DnsService()
        port = svc.start()
        try:
            client = self._connect(port)
            client.sendall(b"\x00\x00\x00\x20abc")
            client.shutdown(socket.SHUT_WR)
            client.close()
            svc.join(timeout=3.0)
            self.assertTrue(svc.errors)
            thread = getattr(svc, "_thread", None)
            if thread is not None:
                self.assertFalse(thread.is_alive())
        finally:
            svc.close()

        # send failure: RST before the worker writes its reply
        import threading

        entered = threading.Event()
        release = threading.Event()

        class DelayedNetwork(Network):
            def handle(self, packet):
                entered.set()
                assert release.wait(timeout=3.0)
                return super().handle(packet)

        net = DelayedNetwork()
        svc = DnsService(network=net)
        port = svc.start()
        try:
            client = self._connect(port)
            client.sendall(frame(dns_query_frame("web.os01.test", 0x2020, 41001)))
            self.assertTrue(entered.wait(timeout=3.0))
            client.setsockopt(
                socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0)
            )
            client.close()
            time.sleep(0.05)
            release.set()
            svc.join(timeout=3.0)
            self.assertTrue(svc.errors)
            self.assertEqual(net.queries[0].action, "")
            thread = getattr(svc, "_thread", None)
            if thread is not None:
                self.assertFalse(thread.is_alive())
        finally:
            svc.close()

        # close with no connection ever made
        svc = DnsService()
        svc.start()
        svc.close()
        svc.close()
        self.assertEqual(svc.errors, [])
        thread = getattr(svc, "_thread", None)
        if thread is not None:
            self.assertFalse(thread.is_alive())

        # close while worker is blocked reading
        svc = DnsService()
        port = svc.start()
        client = self._connect(port)
        try:
            started = time.monotonic()
            svc.close()
            self.assertLess(time.monotonic() - started, 3.0)
            svc.close()
            self.assertEqual(svc.errors, [])
            thread = getattr(svc, "_thread", None)
            if thread is not None:
                self.assertFalse(thread.is_alive())
        finally:
            client.close()



# ── Evidence validation tests (Task 3) ──────────────────────────────

VALID_OUTPUT = (
    "dhcp 10.0.2.20 PASS\n"
    "literal 0 0 192.0.2.10 80 PASS\n"
    "a 0 12 10.0.2.2 80 PASS\n"
    "missing -2 10 - 0 PASS\n"
    "silent -3 5000 - 0 PASS\n"
)


def _feed_payloads(payloads: list[dict]) -> object:
    from qemutests.harness.proto_v2 import TestChanParser, format_v2_frame

    parser = TestChanParser()
    for seq, payload in enumerate(payloads):
        parser.feed(format_v2_frame(seq, payload))
    return parser.finish()


def _default_payloads(output: str = VALID_OUTPUT, *, chunk_size: int = 40) -> list[dict]:
    payloads: list[dict] = [
        {"ev": "start", "id": "curl-dns"},
        {"ev": "select", "id": "dns", "req": True},
        {"ev": "begin", "id": "dns"},
    ]
    chunks = [output[i : i + chunk_size] for i in range(0, len(output), chunk_size)]
    if not chunks:
        chunks = [""]
    for index, chunk in enumerate(chunks):
        payloads.append(
            {
                "ev": "output",
                "id": "dns",
                "stream": "stdout",
                "chunk": index,
                "data": chunk,
            }
        )
    payloads.append({"ev": "pass", "id": "dns"})
    payloads.append({"ev": "end", "id": "curl-dns", "rc": 0})
    return payloads


class EvidenceTests(unittest.TestCase):
    def _validate_guest(self, payloads, *, raw_override: bytes | None = None):
        from qemutests.curl_dns_e2e import validate_guest

        if raw_override is not None:
            from qemutests.harness.proto_v2 import TestChanParser

            parser = TestChanParser()
            parser.feed(raw_override)
            result = parser.finish()
        else:
            result = _feed_payloads(payloads)
        return validate_guest(result)

    def test_guest(self):
        import copy

        self.assertEqual(self._validate_guest(_default_payloads()), [])

        for value in ("4500", "7000"):
            with self.subTest(silent=value):
                output = VALID_OUTPUT.replace("silent -3 5000", f"silent -3 {value}")
                self.assertEqual(
                    self._validate_guest(_default_payloads(output)), []
                )
        for value in ("4499", "7001"):
            with self.subTest(silent_bad=value):
                output = VALID_OUTPUT.replace("silent -3 5000", f"silent -3 {value}")
                self.assertTrue(self._validate_guest(_default_payloads(output)))

        mutated_outputs = {
            "literal address": VALID_OUTPUT.replace("192.0.2.10", "192.0.2.11"),
            "a address": VALID_OUTPUT.replace("10.0.2.2", "10.0.2.9"),
            "port": VALID_OUTPUT.replace("80 PASS", "81 PASS", 1),
            "literal rc": VALID_OUTPUT.replace("literal 0 0", "literal 1 0"),
            "a rc": VALID_OUTPUT.replace("a 0 12", "a -2 12"),
            "missing rc": VALID_OUTPUT.replace("missing -2 10", "missing 0 10"),
            "silent rc": VALID_OUTPUT.replace("silent -3 5000", "silent -2 5000"),
            "negative duration": VALID_OUTPUT.replace("a 0 12", "a 0 -1"),
            "non-int duration": VALID_OUTPUT.replace("a 0 12", "a 0 abc"),
            "fail status": VALID_OUTPUT.replace("a 0 12 10.0.2.2 80 PASS", "a 0 12 10.0.2.2 80 FAIL"),
            "delete line": VALID_OUTPUT.replace("a 0 12 10.0.2.2 80 PASS\n", ""),
            "duplicate line": VALID_OUTPUT.replace(
                "missing -2 10 - 0 PASS\n",
                "missing -2 10 - 0 PASS\nmissing -2 10 - 0 PASS\n",
            ),
            "swap lines": VALID_OUTPUT.replace(
                "literal 0 0 192.0.2.10 80 PASS\na 0 12 10.0.2.2 80 PASS",
                "a 0 12 10.0.2.2 80 PASS\nliteral 0 0 192.0.2.10 80 PASS",
            ),
            "wrong dhcp": VALID_OUTPUT.replace("10.0.2.20", "10.0.2.21"),
            "truncated output": VALID_OUTPUT.splitlines()[0] + "\n",
        }
        for label, output in mutated_outputs.items():
            with self.subTest(label=label):
                self.assertTrue(self._validate_guest(_default_payloads(output)))

        # Event-stream mutations
        base = _default_payloads()

        def index_of(payloads, ev):
            return next(i for i, p in enumerate(payloads) if p["ev"] == ev)

        payloads = copy.deepcopy(base)
        del payloads[index_of(payloads, "end")]
        self.assertTrue(self._validate_guest(payloads), "missing end")

        payloads = copy.deepcopy(base)
        del payloads[index_of(payloads, "select")]
        self.assertTrue(self._validate_guest(payloads), "missing select")

        payloads = copy.deepcopy(base)
        del payloads[index_of(payloads, "begin")]
        self.assertTrue(self._validate_guest(payloads), "missing begin")

        payloads = copy.deepcopy(base)
        payloads = [p for p in payloads if p["ev"] != "output"]
        self.assertTrue(self._validate_guest(payloads), "missing output")

        payloads = copy.deepcopy(base)
        bi = index_of(payloads, "begin")
        oi = index_of(payloads, "output")
        payloads[bi], payloads[oi] = payloads[oi], payloads[bi]
        self.assertTrue(self._validate_guest(payloads), "swap begin/output")

        payloads = copy.deepcopy(base)
        loop = payloads[:]
        si = index_of(loop, "select")
        payloads.insert(si + 1, copy.deepcopy(payloads[si]))
        self.assertTrue(self._validate_guest(payloads), "duplicate select")

        payloads = copy.deepcopy(base)
        pi = index_of(payloads, "pass")
        payloads.insert(pi + 1, copy.deepcopy(payloads[pi]))
        self.assertTrue(self._validate_guest(payloads), "duplicate pass")

        payloads = copy.deepcopy(base)
        pi = index_of(payloads, "pass")
        payloads[pi] = {"ev": "fail", "id": "dns", "rc": 1}
        self.assertTrue(self._validate_guest(payloads), "fail event")

        payloads = copy.deepcopy(base)
        pi = index_of(payloads, "pass")
        payloads.insert(pi, {"ev": "skip", "id": "dns"})
        self.assertTrue(self._validate_guest(payloads), "skip event")

        payloads = copy.deepcopy(base)
        payloads[index_of(payloads, "end")]["rc"] = 1
        self.assertTrue(self._validate_guest(payloads), "nonzero end rc")

        payloads = copy.deepcopy(base)
        last_output = max(
            i for i, p in enumerate(payloads) if p["ev"] == "output"
        )
        payloads[last_output]["truncated"] = True
        self.assertTrue(self._validate_guest(payloads), "truncated output event")

        payloads = copy.deepcopy(base)
        outputs = [i for i, p in enumerate(payloads) if p["ev"] == "output"]
        payloads[outputs[0]]["data"], payloads[outputs[1]]["data"] = (
            payloads[outputs[1]]["data"],
            payloads[outputs[0]]["data"],
        )
        self.assertTrue(self._validate_guest(payloads), "reversed output chunks")

        for i in range(len(base)):
            payloads = copy.deepcopy(base)
            payloads[i]["id"] = "other"
            with self.subTest(event_id_index=i):
                self.assertTrue(self._validate_guest(payloads))

        # Bad CRC frame
        from qemutests.harness.proto_v2 import format_v2_frame

        raw = b""
        for seq, payload in enumerate(base):
            line = format_v2_frame(seq, payload)
            if seq == 0:
                prefix, _, rest = line.partition(b" crc=")
                crc_hex, _, json_part = rest.partition(b" ")
                bad = b"0000" if crc_hex != b"0000" else b"ffff"
                line = prefix + b" crc=" + bad + b" " + json_part
            raw += line
        self.assertTrue(self._validate_guest(None, raw_override=raw), "bad crc")

    def _network_with_queries(self):
        from qemutests.curl_dns_service import Network

        net = Network()
        request_opts = (
            bytes([53, 1, 3, 50, 4])
            + socket.inet_aton("10.0.2.20")
            + bytes([54, 4])
            + socket.inet_aton("10.0.2.2")
            + bytes([255])
        )
        ack_reply = net.handle(dhcp_request(0x1000, request_opts))
        self.assertIsNotNone(ack_reply)
        net.sent()
        for name, txid, port in (
            ("web.os01.test", 0x2001, 40001),
            ("missing.os01.test", 0x2002, 40002),
            ("silent.os01.test", 0x2003, 40003),
        ):
            reply = net.handle(dns_query_frame(name, txid, port))
            if reply is not None:
                net.sent()
        return net

    def test_network(self):
        from qemutests.curl_dns_e2e import validate_network
        from qemutests.curl_dns_service import Query

        net = self._network_with_queries()
        self.assertEqual(validate_network(net, []), [])

        net = self._network_with_queries()
        net.acks = 0
        self.assertTrue(validate_network(net, []), "missing ACK")

        net = self._network_with_queries()
        net.queries[0].action = "nxdomain"
        self.assertTrue(validate_network(net, []), "changed action")

        net = self._network_with_queries()
        net.queries.insert(1, Query("extra.os01.test", 1, 9999, "a"))
        self.assertTrue(validate_network(net, []), "inserted name")

        net = self._network_with_queries()
        net.queries.pop()
        self.assertTrue(validate_network(net, []), "missing silent")

        net = self._network_with_queries()
        net.queries.append(Query("web.os01.test", 1, 9999, "a"))
        self.assertTrue(validate_network(net, []), "duplicate")

        net = self._network_with_queries()
        net.queries[0], net.queries[1] = net.queries[1], net.queries[0]
        self.assertTrue(validate_network(net, []), "out of order")

        net = self._network_with_queries()
        self.assertTrue(validate_network(net, ["worker send: broken"]), "thread error")

        net = self._network_with_queries()
        net.errors.append("invalid DNS query")
        self.assertTrue(validate_network(net, []), "network error")


if __name__ == "__main__":
    unittest.main()
