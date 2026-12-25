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


if __name__ == "__main__":
    unittest.main()
