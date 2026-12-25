#!/usr/bin/env python3
"""Isolated QEMU Ethernet fixture for CURL-2 DHCP/ARP/DNS scenarios.

Frames arrive from QEMU's ``-netdev socket`` backend as a 4-byte big-endian
length followed by the raw Ethernet frame.  Each run owns one ``Network``
instance; ``Network.handle()`` returns the reply frame (or ``None``) and the
caller confirms delivery with ``Network.sent()``.
"""

from __future__ import annotations

import socket
import struct

MAX_FRAME_LEN = 1518
ETHERTYPE_IPV4 = 0x0800
ETHERTYPE_ARP = 0x0806

OUR_MAC = bytes.fromhex("020000000002")
BROADCAST_MAC = b"\xff" * 6

GATEWAY_IP = socket.inet_aton("10.0.2.2")
DNS_IP = socket.inet_aton("10.0.2.3")
LEASE_IP = socket.inet_aton("10.0.2.20")
SUBNET_MASK = socket.inet_aton("255.255.255.0")
BROADCAST_IP = b"\xff\xff\xff\xff"
ZERO_IP = b"\x00\x00\x00\x00"

DHCP_MAGIC = b"\x63\x82\x53\x63"
DHCP_LEASE_SECONDS = 3600
ARP_TARGETS = (GATEWAY_IP, DNS_IP)


def _recv_exact(sock: socket.socket, count: int, *, allow_clean_eof: bool) -> bytes | None:
    buf = bytearray()
    while len(buf) < count:
        try:
            chunk = sock.recv(count - len(buf))
        except InterruptedError:
            continue
        if not chunk:
            if not buf and allow_clean_eof:
                return None
            raise ValueError(
                f"truncated frame stream: got {len(buf)} of {count} bytes before EOF"
            )
        buf.extend(chunk)
    return bytes(buf)


def frame(payload: bytes) -> bytes:
    """Prefix an Ethernet frame with its 4-byte big-endian length."""
    return struct.pack("!I", len(payload)) + payload


def read_frame(sock: socket.socket) -> bytes | None:
    """Read one length-prefixed frame from a QEMU socket netdev stream.

    Returns ``None`` only on a clean EOF at a frame boundary.
    """
    header = _recv_exact(sock, 4, allow_clean_eof=True)
    if header is None:
        return None
    (length,) = struct.unpack("!I", header)
    if length == 0 or length > MAX_FRAME_LEN:
        raise ValueError(f"invalid frame length {length}")
    payload = _recv_exact(sock, length, allow_clean_eof=False)
    assert payload is not None
    return payload


def checksum(data: bytes) -> int:
    """16-bit one's-complement checksum; a zero result encodes as 0xffff."""
    if len(data) % 2:
        data += b"\x00"
    total = 0
    for i in range(0, len(data), 2):
        total += (data[i] << 8) | data[i + 1]
    while total >> 16:
        total = (total & 0xFFFF) + (total >> 16)
    result = (~total) & 0xFFFF
    return result if result != 0 else 0xFFFF


def _ipv4_packet(
    src_ip: bytes,
    dst_ip: bytes,
    protocol: int,
    payload: bytes,
    *,
    ident: int = 0,
    ttl: int = 64,
    flags_frag: int = 0,
) -> bytes:
    total_len = 20 + len(payload)
    header = struct.pack(
        "!BBHHHBBH4s4s",
        0x45,
        0,
        total_len,
        ident,
        flags_frag,
        ttl,
        protocol,
        0,
        src_ip,
        dst_ip,
    )
    header = header[:10] + struct.pack("!H", checksum(header)) + header[12:]
    return header + payload


def _udp_datagram(
    src_ip: bytes,
    dst_ip: bytes,
    src_port: int,
    dst_port: int,
    payload: bytes,
) -> bytes:
    length = 8 + len(payload)
    udp = struct.pack("!HHHH", src_port, dst_port, length, 0) + payload
    pseudo = (
        src_ip
        + dst_ip
        + struct.pack("!BBH", 0, 17, length)
    )
    csum = checksum(pseudo + udp)
    return struct.pack("!HHHH", src_port, dst_port, length, csum) + payload


def _ethernet(dst_mac: bytes, src_mac: bytes, ethertype: int, payload: bytes) -> bytes:
    return dst_mac + src_mac + struct.pack("!H", ethertype) + payload


def _parse_udp(ip: bytes) -> tuple[bytes, bytes, int, int, bytes] | None:
    """Parse an Ethernet payload starting at IPv4; return UDP tuple or None."""
    if len(ip) < 20:
        return None
    version = ip[0] >> 4
    ihl = (ip[0] & 0x0F) * 4
    if version != 4 or ihl < 20 or ihl > len(ip):
        return None
    total_len = struct.unpack("!H", ip[2:4])[0]
    if total_len < ihl or total_len > len(ip):
        return None
    flags_frag = struct.unpack("!H", ip[6:8])[0]
    if flags_frag & 0x3FFF:  # MF or nonzero fragment offset
        return None
    if ip[9] != 17:
        return None
    src_ip = ip[12:16]
    dst_ip = ip[16:20]
    udp = ip[ihl:total_len]
    if len(udp) < 8:
        return None
    src_port, dst_port, udp_len, _ = struct.unpack("!HHHH", udp[:8])
    if udp_len < 8 or udp_len > len(udp):
        return None
    return src_ip, dst_ip, src_port, dst_port, udp[8:udp_len]


def _parse_dhcp_options(raw: bytes) -> dict[int, bytes] | None:
    options: dict[int, bytes] = {}
    i = 0
    while i < len(raw):
        code = raw[i]
        if code == 0:
            i += 1
            continue
        if code == 255:
            return options
        if i + 2 > len(raw):
            return None
        length = raw[i + 1]
        if i + 2 + length > len(raw):
            return None
        options[code] = raw[i + 2 : i + 2 + length]
        i += 2 + length
    return options


def _dhcp_reply(request: bytes, msg_type: int, *, include_lease: bool) -> bytes | None:
    if len(request) < 240 or request[236:240] != DHCP_MAGIC:
        return None
    if request[0] != 1 or request[1] != 1 or request[2] != 6:
        return None
    xid = request[4:8]
    flags = request[10:12]
    chaddr = request[28:44]

    bootp = struct.pack(
        "!BBBBIHH4s4s4s4s16s64s128s",
        2,
        1,
        6,
        0,
        struct.unpack("!I", xid)[0],
        0,
        struct.unpack("!H", flags)[0],
        ZERO_IP,
        LEASE_IP,
        GATEWAY_IP,
        ZERO_IP,
        chaddr,
        b"\x00" * 64,
        b"\x00" * 128,
    )
    options = bytearray()
    options += bytes([53, 1, msg_type])
    options += bytes([54, 4]) + GATEWAY_IP
    if include_lease:
        options += bytes([51, 4]) + struct.pack("!I", DHCP_LEASE_SECONDS)
        options += bytes([1, 4]) + SUBNET_MASK
        options += bytes([3, 4]) + GATEWAY_IP
        options += bytes([6, 4]) + DNS_IP
    options += bytes([255])
    payload = bootp + DHCP_MAGIC + bytes(options)
    udp = _udp_datagram(GATEWAY_IP, BROADCAST_IP, 67, 68, payload)
    ip = _ipv4_packet(GATEWAY_IP, BROADCAST_IP, 17, udp)
    return _ethernet(BROADCAST_MAC, OUR_MAC, ETHERTYPE_IPV4, ip)


def _handle_arp(packet: bytes) -> bytes | None:
    if len(packet) < 14 + 28:
        return None
    (
        htype,
        ptype,
        hlen,
        plen,
        oper,
        sha,
        spa,
        _tha,
        tpa,
    ) = struct.unpack("!HHBBH6s4s6s4s", packet[14:42])
    if (htype, ptype, hlen, plen, oper) != (1, 0x0800, 6, 4, 1):
        return None
    if tpa not in ARP_TARGETS:
        return None
    reply = struct.pack(
        "!HHBBH6s4s6s4s",
        1,
        0x0800,
        6,
        4,
        2,
        OUR_MAC,
        tpa,
        sha,
        spa,
    )
    return _ethernet(sha, OUR_MAC, ETHERTYPE_ARP, reply)


class Network:
    """Per-run Ethernet fixture: ARP, DHCP, and (Task 2) DNS responder."""

    def __init__(self) -> None:
        self.acks = 0
        self._pending: list[str] = []

    def _confirm_pending(self) -> None:
        if not self._pending:
            return
        action = self._pending.pop(0)
        if action == "ack":
            self.acks += 1

    def sent(self) -> None:
        """Confirm that the caller successfully sent the last reply."""
        self._confirm_pending()

    def handle(self, packet: bytes) -> bytes | None:
        if len(packet) < 14:
            return None
        ethertype = struct.unpack("!H", packet[12:14])[0]
        if ethertype == ETHERTYPE_ARP:
            return _handle_arp(packet)
        if ethertype != ETHERTYPE_IPV4:
            return None
        parsed = _parse_udp(packet[14:])
        if parsed is None:
            return None
        src_ip, dst_ip, src_port, dst_port, payload = parsed
        if dst_port != 67 or src_port != 68:
            return None
        reply = self._handle_dhcp(payload)
        return reply

    def _handle_dhcp(self, payload: bytes) -> bytes | None:
        if len(payload) < 240 or payload[:4] != b"\x01\x01\x06\x00":
            return None
        if payload[236:240] != DHCP_MAGIC:
            return None
        options = _parse_dhcp_options(payload[240:])
        if options is None:
            return None
        msg_raw = options.get(53)
        if not msg_raw or len(msg_raw) != 1:
            return None
        msg_type = msg_raw[0]
        if msg_type == 1:  # DISCOVER -> OFFER
            reply = _dhcp_reply(payload, 2, include_lease=True)
            if reply is not None:
                self._pending.append("offer")
            return reply
        if msg_type == 3:  # REQUEST -> ACK
            requested = options.get(50)
            if requested is not None and requested != LEASE_IP:
                return None
            server_id = options.get(54)
            if server_id is not None and server_id != GATEWAY_IP:
                return None
            reply = _dhcp_reply(payload, 5, include_lease=True)
            if reply is not None:
                self._pending.append("ack")
            return reply
        return None
