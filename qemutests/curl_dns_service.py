#!/usr/bin/env python3
"""Isolated QEMU Ethernet fixture for CURL-2 DHCP/ARP/DNS scenarios.

Frames arrive from QEMU's ``-netdev socket`` backend as a 4-byte big-endian
length followed by the raw Ethernet frame.  Each run owns one ``Network``
instance; ``Network.handle()`` returns the reply frame (or ``None``) and the
caller confirms delivery with ``Network.sent()``.
"""

from __future__ import annotations

import select
import socket
import struct
import threading
from dataclasses import dataclass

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

DNS_PORT = 53
DNS_TTL = 60
DNS_RDATA_A = b"\x0a\x00\x02\x02"
EXPECTED_DNS_QUESTIONS = (
    ("web.os01.test", "a"),
    ("missing.os01.test", "nxdomain"),
    ("silent.os01.test", "drop"),
)
DNS_ACTIONS = dict(EXPECTED_DNS_QUESTIONS)


@dataclass
class Query:
    name: str
    txid: int
    port: int
    action: str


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


def _parse_dns_question(payload: bytes) -> tuple[int, int, str, bytes]:
    """Validate a standard query and return (txid, flags, name, question bytes)."""
    if len(payload) < 12:
        raise ValueError("DNS header truncated")
    txid, flags, qdcount, _an, _ns, _ar = struct.unpack("!HHHHHH", payload[:12])
    if flags & 0x8000:
        raise ValueError("DNS query has QR=1")
    if ((flags >> 11) & 0x0F) != 0:
        raise ValueError("unsupported DNS opcode")
    if qdcount != 1:
        raise ValueError(f"DNS QDCOUNT={qdcount}, expected 1")
    offset = 12
    labels: list[str] = []
    wire_len = 0
    while True:
        if offset >= len(payload):
            raise ValueError("truncated DNS question name")
        length = payload[offset]
        if length == 0:
            offset += 1
            break
        if length & 0xC0:
            raise ValueError("compressed or reserved DNS label")
        if length > 63:
            raise ValueError("DNS label too long")
        offset += 1
        if offset + length > len(payload):
            raise ValueError("truncated DNS label")
        raw_label = payload[offset : offset + length]
        try:
            label = raw_label.decode("ascii")
        except UnicodeDecodeError as exc:
            raise ValueError("non-ASCII DNS label") from exc
        offset += length
        wire_len += length + 1
        if wire_len > 255:
            raise ValueError("DNS name too long")
        labels.append(label)
        if len(labels) > 127:
            raise ValueError("too many DNS labels")
    if offset + 4 > len(payload):
        raise ValueError("truncated DNS question type/class")
    qtype, qclass = struct.unpack("!HH", payload[offset : offset + 4])
    offset += 4
    if qtype != 1:
        raise ValueError(f"unsupported DNS QTYPE={qtype}")
    if qclass != 1:
        raise ValueError(f"unsupported DNS QCLASS={qclass}")
    if offset != len(payload):
        raise ValueError("trailing bytes after DNS question")
    name = ".".join(labels).lower()
    return txid, flags, name, payload[12:offset]


def _dns_response(
    dst_mac: bytes,
    dst_port: int,
    txid: int,
    request_flags: int,
    question: bytes,
    rcode: int,
    include_a: bool,
) -> bytes:
    flags = 0x8000 | (request_flags & 0x0100) | 0x0080 | rcode
    ancount = 1 if include_a else 0
    payload = bytearray(struct.pack("!HHHHHH", txid, flags, 1, ancount, 0, 0))
    payload += question
    if include_a:
        payload += b"\xc0\x0c" + struct.pack("!HHIH", 1, 1, DNS_TTL, 4) + DNS_RDATA_A
    udp = _udp_datagram(DNS_IP, LEASE_IP, DNS_PORT, dst_port, bytes(payload))
    ip = _ipv4_packet(DNS_IP, LEASE_IP, 17, udp)
    return _ethernet(dst_mac, OUR_MAC, ETHERTYPE_IPV4, ip)


class Network:
    """Per-run Ethernet fixture: ARP, DHCP, and controlled DNS responder."""

    def __init__(self) -> None:
        self.acks = 0
        self.queries: list[Query] = []
        self.errors: list[str] = []
        self._pending: list[tuple] = []
        self._expected_index = 0
        self._seen_names: set[str] = set()

    def sent(self) -> None:
        """Confirm that the caller successfully sent the last reply."""
        if not self._pending:
            return
        pending = self._pending.pop(0)
        kind = pending[0]
        if kind == "ack":
            self.acks += 1
        elif kind == "query":
            _, query, action = pending
            query.action = action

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
        eth_src = packet[6:12]
        if dst_port == 67 and src_port == 68:
            return self._handle_dhcp(payload)
        if dst_ip == DNS_IP or dst_port == DNS_PORT:
            return self._handle_dns(eth_src, src_ip, dst_ip, src_port, dst_port, payload)
        return None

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
                self._pending.append(("offer",))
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
                self._pending.append(("ack",))
            return reply
        return None

    def _handle_dns(
        self,
        eth_src: bytes,
        src_ip: bytes,
        dst_ip: bytes,
        src_port: int,
        dst_port: int,
        payload: bytes,
    ) -> bytes | None:
        if dst_port != DNS_PORT:
            self.errors.append(f"DNS query to wrong destination port {dst_port}")
            return None
        if dst_ip != DNS_IP:
            self.errors.append(
                f"DNS query to unexpected destination IP {socket.inet_ntoa(dst_ip)}"
            )
            return None
        if src_ip != LEASE_IP:
            self.errors.append(
                f"DNS query from unexpected source IP {socket.inet_ntoa(src_ip)}"
            )
            return None
        try:
            txid, flags, name, question = _parse_dns_question(payload)
        except ValueError as exc:
            self.errors.append(f"invalid DNS query: {exc}")
            return None
        action = DNS_ACTIONS.get(name)
        if action is None:
            self.errors.append(f"unexpected DNS name {name!r}")
            return None
        if self._expected_index >= len(EXPECTED_DNS_QUESTIONS):
            self.errors.append(f"unexpected DNS query {name!r} after all cases completed")
            return None
        expected_name, _expected_action = EXPECTED_DNS_QUESTIONS[self._expected_index]
        if name != expected_name:
            if name in self._seen_names:
                self.errors.append(
                    f"duplicate DNS query {name!r} at position {self._expected_index}"
                )
            else:
                self.errors.append(
                    f"out-of-order DNS query {name!r} at position {self._expected_index} "
                    f"(expected {expected_name!r})"
                )
            return None
        query = Query(
            name=name,
            txid=txid,
            port=src_port,
            action="drop" if action == "drop" else "",
        )
        self.queries.append(query)
        self._seen_names.add(name)
        self._expected_index += 1
        if action == "drop":
            return None
        include_a = action == "a"
        reply = _dns_response(
            eth_src,
            src_port,
            txid,
            flags,
            question,
            0 if include_a else 3,
            include_a,
        )
        self._pending.append(("query", query, action))
        return reply


class DnsService:
    """Single-connection loopback TCP worker feeding ``Network.handle``."""

    def __init__(self, network: Network | None = None) -> None:
        self.network = network if network is not None else Network()
        self.errors: list[str] = []
        self._listen: socket.socket | None = None
        self._conn: socket.socket | None = None
        self._thread: threading.Thread | None = None
        self._lock = threading.Lock()
        self._shutdown_expected = False
        self._closing = False
        self._reported_join_timeout = False

    def start(self) -> int:
        if self._listen is not None or self._thread is not None:
            raise RuntimeError("DnsService already started")
        listen_sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        listen_sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        listen_sock.bind(("127.0.0.1", 0))
        listen_sock.listen(1)
        self._listen = listen_sock
        port = listen_sock.getsockname()[1]
        thread = threading.Thread(
            target=self._run, name="curl-dns-service", daemon=True
        )
        self._thread = thread
        thread.start()
        return port

    def expect_shutdown(self) -> None:
        self._shutdown_expected = True

    def _record_error(self, message: str) -> None:
        with self._lock:
            self.errors.append(message)

    def _accept(self) -> socket.socket | None:
        listen_sock = self._listen
        while listen_sock is not None and not self._closing:
            try:
                ready, _, _ = select.select([listen_sock], [], [], 0.05)
            except (OSError, ValueError):
                if self._closing:
                    return None
                raise
            if not ready:
                continue
            try:
                conn, _addr = listen_sock.accept()
            except OSError as exc:
                if self._closing:
                    return None
                raise exc
            with self._lock:
                if self._closing:
                    try:
                        conn.close()
                    except OSError:
                        pass
                    return None
                self._conn = conn
            return conn
        return None

    def _run(self) -> None:
        conn: socket.socket | None = None
        try:
            conn = self._accept()
            if conn is None:
                return
            while True:
                try:
                    raw = read_frame(conn)
                except ValueError as exc:
                    self._record_error(f"worker read: {exc}")
                    return
                except OSError as exc:
                    if self._closing:
                        return
                    self._record_error(f"worker read: {exc!r}")
                    return
                if raw is None:
                    if self._closing or self._shutdown_expected:
                        return
                    self._record_error("worker: unexpected EOF before shutdown")
                    return
                try:
                    reply = self.network.handle(raw)
                except Exception as exc:  # noqa: BLE001
                    self._record_error(f"worker handle: {exc!r}")
                    return
                if reply is not None:
                    try:
                        conn.sendall(frame(reply))
                    except OSError as exc:
                        self._record_error(f"worker send: {exc!r}")
                        return
                    self.network.sent()
        except Exception as exc:  # noqa: BLE001
            if not self._closing:
                self._record_error(f"worker: {exc!r}")
        finally:
            with self._lock:
                if self._conn is conn:
                    self._conn = None
            if conn is not None:
                try:
                    conn.close()
                except OSError:
                    pass

    def join(self, timeout: float) -> None:
        thread = self._thread
        if thread is None:
            return
        if thread is not threading.current_thread():
            thread.join(timeout)
        if thread.is_alive():
            with self._lock:
                if not self._reported_join_timeout:
                    self._reported_join_timeout = True
                    self.errors.append(
                        f"service worker did not exit within {timeout}s"
                    )

    def close(self) -> None:
        with self._lock:
            self._closing = True
            listen_sock = self._listen
            self._listen = None
            conn = self._conn
        if listen_sock is not None:
            try:
                listen_sock.close()
            except OSError:
                pass
        if conn is not None:
            try:
                conn.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
        thread = self._thread
        if thread is not None and thread is not threading.current_thread():
            thread.join(timeout=5.0)
            if thread.is_alive():
                with self._lock:
                    if not self._reported_join_timeout:
                        self._reported_join_timeout = True
                        self.errors.append("service worker did not exit after close")
        with self._lock:
            conn = self._conn
            self._conn = None
        if conn is not None:
            try:
                conn.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            try:
                conn.close()
            except OSError:
                pass
