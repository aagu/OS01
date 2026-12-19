#!/usr/bin/env python3
"""ECDSA P-256 signing and trust-root helpers for ospkg v2 releases.

The on-disk formats are intentionally simple, strict and LF-only so the
guest-side C verifier can parse them without a JSON dependency:

release.json signature (snapshots/<id>/release.sig):
    ospkg-sig-v2
    alg=ecdsa-p256-sha256
    key_id=<id>
    r=<64 lowercase hex>
    s=<64 lowercase hex>

The signed message is b"ospkg-release-v2\n" + exact release.json bytes.

channel pointer (channels/<channel>/<arch>/<platform>/<abi>/current):
    ospkg-current-v2
    format=2
    channel=<testing|stable>
    arch=<arch>
    platform=<platform>
    abi=<abi>
    sequence=<positive integer>
    snapshot=<snapshot id>
    release_sha256=<64 lowercase hex>
    alg=ecdsa-p256-sha256
    key_id=<id>
    r=<64 lowercase hex>
    s=<64 lowercase hex>

The signed message is the exact file prefix from the first line through the
release_sha256 line (inclusive newline).
"""

from __future__ import annotations

import hashlib
import hmac
import json
import os
import re
from pathlib import Path
from typing import Any

# NIST P-256 (secp256r1) parameters
P = 0xFFFFFFFF00000001000000000000000000000000FFFFFFFFFFFFFFFFFFFFFFFF
A = P - 3
B = 0x5AC635D8AA3A93E7B3EBBD55769886BC651D06B0CC53B0F63BCE3C3E27D2604B
N = 0xFFFFFFFF00000000FFFFFFFFFFFFFFFFBCE6FAADA7179E84F3B9CAC2FC632551
GX = 0x6B17D1F2E12C4247F8BCE6E563A440F277037D812DEB33A0F4A13945D898C296
GY = 0x4FE342E2FE1A7F9B8EE7EB4A7C0F9E162BCE33576B315ECECBB6406837BF51F5

ALG = "ecdsa-p256-sha256"
CHANNELS = ("testing", "stable")
RELEASE_DOMAIN = b"ospkg-release-v2\n"
CURRENT_HEADER = b"ospkg-current-v2\n"
SIG_HEADER = b"ospkg-sig-v2\n"

HEX64_RE = re.compile(r"^[0-9a-f]{64}$")
PUBKEY_RE = re.compile(r"^04[0-9a-f]{128}$")
KEY_ID_RE = re.compile(r"^[A-Za-z0-9._-]{1,48}$")
SNAPSHOT_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$")


class SigningError(ValueError):
    pass


def _sha256(data: bytes) -> bytes:
    return hashlib.sha256(data).digest()


def _point_add(p1: tuple[int, int] | None, p2: tuple[int, int] | None) -> tuple[int, int] | None:
    if p1 is None:
        return p2
    if p2 is None:
        return p1
    x1, y1 = p1
    x2, y2 = p2
    if x1 == x2 and (y1 + y2) % P == 0:
        return None
    if p1 == p2:
        lam = ((3 * x1 * x1 + A) * pow(2 * y1, -1, P)) % P
    else:
        lam = ((y2 - y1) * pow((x2 - x1) % P, -1, P)) % P
    x3 = (lam * lam - x1 - x2) % P
    y3 = (lam * (x1 - x3) - y1) % P
    return (x3, y3)


def _point_mul(k: int, point: tuple[int, int] | None) -> tuple[int, int] | None:
    if k < 0:
        if point is None:
            return None
        return _point_mul(-k, (point[0], (-point[1]) % P))
    result = None
    addend = point
    while k:
        if k & 1:
            result = _point_add(result, addend)
        addend = _point_add(addend, addend)
        k >>= 1
    return result


def _is_on_curve(x: int, y: int) -> bool:
    return (y * y - (x * x * x + A * x + B)) % P == 0


def public_key_from_scalar(d_hex: str) -> str:
    try:
        d = int(d_hex, 16)
    except ValueError as exc:
        raise SigningError("private scalar is not hex") from exc
    if not 1 <= d < N:
        raise SigningError("private scalar out of range")
    pt = _point_mul(d, (GX, GY))
    if pt is None:
        raise SigningError("private scalar produced point at infinity")
    x, y = pt
    return "04" + x.to_bytes(32, "big").hex() + y.to_bytes(32, "big").hex()


def private_key_from_scalar(key_id: str, channel: str, d_hex: str) -> dict[str, Any]:
    if not KEY_ID_RE.fullmatch(key_id or ""):
        raise SigningError(f"invalid key_id {key_id!r}")
    if channel not in CHANNELS:
        raise SigningError(f"invalid channel {channel!r}")
    try:
        d = int(d_hex, 16)
    except ValueError as exc:
        raise SigningError("private scalar is not hex") from exc
    if not 1 <= d < N:
        raise SigningError("private scalar out of range")
    d_norm = f"{d:064x}"
    return {
        "alg": ALG,
        "key_id": key_id,
        "channel": channel,
        "d": d_norm,
        "public_key": public_key_from_scalar(d_norm),
    }


def generate_private_key(key_id: str, channel: str) -> dict[str, Any]:
    return private_key_from_scalar(key_id, channel, os.urandom(32).hex())


def load_private_key(path: str | os.PathLike[str]) -> dict[str, Any]:
    try:
        data = json.loads(Path(path).read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise SigningError(f"cannot read private key {path}: {exc}") from exc
    if not isinstance(data, dict):
        raise SigningError("private key file must contain an object")
    if data.get("alg") not in (None, ALG):
        raise SigningError(f"unsupported key algorithm {data.get('alg')!r}")
    key = private_key_from_scalar(str(data.get("key_id", "")), str(data.get("channel", "")), str(data.get("d", "")))
    if "public_key" in data and data["public_key"] != key["public_key"]:
        raise SigningError("private key public_key field does not match scalar")
    return key


def load_trust(path: str | os.PathLike[str]) -> list[dict[str, str]]:
    try:
        data = json.loads(Path(path).read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise SigningError(f"cannot read trust config {path}: {exc}") from exc
    return validate_trust(data)


def validate_trust(data: Any) -> list[dict[str, str]]:
    if not isinstance(data, dict) or data.get("format") != 1:
        raise SigningError("trust config must be an object with format 1")
    keys = data.get("keys")
    if not isinstance(keys, list) or not keys:
        raise SigningError("trust config must declare a non-empty keys list")
    result: list[dict[str, str]] = []
    seen: set[str] = set()
    for item in keys:
        if not isinstance(item, dict):
            raise SigningError("trust key entry must be an object")
        key_id = item.get("key_id")
        channel = item.get("channel")
        alg = item.get("alg")
        pub = item.get("public_key")
        if not isinstance(key_id, str) or not KEY_ID_RE.fullmatch(key_id):
            raise SigningError(f"invalid trust key_id {key_id!r}")
        if key_id in seen:
            raise SigningError(f"duplicate trust key_id {key_id!r}")
        if channel not in CHANNELS:
            raise SigningError(f"trust key {key_id}: invalid channel {channel!r}")
        if alg != ALG:
            raise SigningError(f"trust key {key_id}: unsupported alg {alg!r}")
        if not isinstance(pub, str) or not PUBKEY_RE.fullmatch(pub):
            raise SigningError(f"trust key {key_id}: public_key must be 65-byte uncompressed P-256 point hex")
        raw = bytes.fromhex(pub)
        x = int.from_bytes(raw[1:33], "big")
        y = int.from_bytes(raw[33:65], "big")
        if not (0 <= x < P and 0 <= y < P and _is_on_curve(x, y)):
            raise SigningError(f"trust key {key_id}: public key is not on P-256")
        seen.add(key_id)
        result.append({"key_id": key_id, "channel": channel, "alg": alg, "public_key": pub})
    return result


def _rfc6979_k(d: int, digest: bytes) -> int:
    # RFC 6979 deterministic nonce for P-256/SHA-256.
    x = d.to_bytes(32, "big")
    h1 = bytes.fromhex(digest.hex())
    v = b"\x01" * 32
    k = b"\x00" * 32
    k = hmac.new(k, v + b"\x00" + x + h1, hashlib.sha256).digest()
    v = hmac.new(k, v, hashlib.sha256).digest()
    k = hmac.new(k, v + b"\x01" + x + h1, hashlib.sha256).digest()
    v = hmac.new(k, v, hashlib.sha256).digest()
    while True:
        v = hmac.new(k, v, hashlib.sha256).digest()
        candidate = int.from_bytes(v, "big")
        if 1 <= candidate < N:
            return candidate
        k = hmac.new(k, v + b"\x00", hashlib.sha256).digest()
        v = hmac.new(k, v, hashlib.sha256).digest()


def sign_message(private_key: dict[str, Any], message: bytes) -> tuple[str, str]:
    try:
        d = int(private_key["d"], 16)
    except (KeyError, ValueError) as exc:
        raise SigningError("private key missing valid scalar") from exc
    if not 1 <= d < N:
        raise SigningError("private scalar out of range")
    digest = _sha256(message)
    z = int.from_bytes(digest, "big")
    k = _rfc6979_k(d, digest)
    pt = _point_mul(k, (GX, GY))
    if pt is None:
        raise SigningError("nonce point at infinity")
    r = pt[0] % N
    if r == 0:
        raise SigningError("signature r is zero")
    s = (pow(k, -1, N) * (z + r * d)) % N
    if s == 0:
        raise SigningError("signature s is zero")
    if s > N // 2:
        s = N - s
    return f"{r:064x}", f"{s:064x}"


def verify_signature(public_key_hex: str, message: bytes, r_hex: str, s_hex: str) -> bool:
    if not isinstance(public_key_hex, str) or not PUBKEY_RE.fullmatch(public_key_hex):
        return False
    if not isinstance(r_hex, str) or not HEX64_RE.fullmatch(r_hex):
        return False
    if not isinstance(s_hex, str) or not HEX64_RE.fullmatch(s_hex):
        return False
    r = int(r_hex, 16)
    s = int(s_hex, 16)
    if not (1 <= r < N and 1 <= s < N):
        return False
    raw = bytes.fromhex(public_key_hex)
    qx = int.from_bytes(raw[1:33], "big")
    qy = int.from_bytes(raw[33:65], "big")
    if not (0 <= qx < P and 0 <= qy < P and _is_on_curve(qx, qy)):
        return False
    z = int.from_bytes(_sha256(message), "big")
    w = pow(s, -1, N)
    u1 = (z * w) % N
    u2 = (r * w) % N
    pt = _point_add(_point_mul(u1, (GX, GY)), _point_mul(u2, (qx, qy)))
    if pt is None:
        return False
    return (pt[0] % N) == r


def _key_envelope(fields: list[tuple[str, str]], key: dict[str, Any], message: bytes) -> bytes:
    r_hex, s_hex = sign_message(key, message)
    lines = [f"{name}={value}" for name, value in fields]
    lines += [
        f"alg={ALG}",
        f"key_id={key['key_id']}",
        f"r={r_hex}",
        f"s={s_hex}",
    ]
    return ("\n".join(lines) + "\n").encode("utf-8")


def make_release_signature(release_bytes: bytes, private_key: dict[str, Any]) -> bytes:
    message = RELEASE_DOMAIN + release_bytes
    r_hex, s_hex = sign_message(private_key, message)
    return (
        "ospkg-sig-v2\n"
        f"alg={ALG}\n"
        f"key_id={private_key['key_id']}\n"
        f"r={r_hex}\n"
        f"s={s_hex}\n"
    ).encode("utf-8")


def _parse_lines(data: bytes, what: str, max_bytes: int = 16384) -> list[str]:
    if not isinstance(data, (bytes, bytearray)) or not data:
        raise SigningError(f"{what}: empty")
    if len(data) > max_bytes:
        raise SigningError(f"{what}: too large")
    if b"\x00" in data or b"\r" in data:
        raise SigningError(f"{what}: must be LF-only without NUL")
    try:
        text = data.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise SigningError(f"{what}: invalid UTF-8") from exc
    if not text.endswith("\n"):
        raise SigningError(f"{what}: missing trailing newline")
    lines = text[:-1].split("\n")
    if any(not line for line in lines):
        raise SigningError(f"{what}: empty line")
    return lines


def parse_release_signature(data: bytes) -> dict[str, Any]:
    lines = _parse_lines(data, "release.sig", 4096)
    if lines[0] != "ospkg-sig-v2":
        raise SigningError("release.sig: missing header")
    fields: dict[str, str] = {}
    for line in lines[1:]:
        if "=" not in line:
            raise SigningError(f"release.sig: malformed line {line!r}")
        k, v = line.split("=", 1)
        if k in fields:
            raise SigningError(f"release.sig: duplicate field {k!r}")
        fields[k] = v
    if set(fields) != {"alg", "key_id", "r", "s"}:
        raise SigningError(f"release.sig: unexpected fields {sorted(fields)}")
    if fields["alg"] != ALG:
        raise SigningError(f"release.sig: unsupported alg {fields['alg']!r}")
    if not KEY_ID_RE.fullmatch(fields["key_id"]):
        raise SigningError("release.sig: invalid key_id")
    if not HEX64_RE.fullmatch(fields["r"]) or not HEX64_RE.fullmatch(fields["s"]):
        raise SigningError("release.sig: invalid r/s")
    return fields


def verify_release_signature(
    sig_bytes: bytes, release_bytes: bytes, trust_keys: list[dict[str, Any]]
) -> dict[str, Any]:
    fields = parse_release_signature(sig_bytes)
    key = next((k for k in trust_keys if k.get("key_id") == fields["key_id"]), None)
    if key is None:
        raise SigningError(f"release.sig: unknown key_id {fields['key_id']!r}")
    if key.get("channel") not in CHANNELS or key.get("alg") != ALG:
        raise SigningError("release.sig: trust key not authorized")
    if not verify_signature(
        key["public_key"], RELEASE_DOMAIN + release_bytes, fields["r"], fields["s"]
    ):
        raise SigningError("release.sig: signature verification failed")
    return {**fields, "channel": key["channel"], "public_key": key["public_key"]}


def make_channel_current(payload: dict[str, Any], private_key: dict[str, Any]) -> bytes:
    try:
        fmt = int(payload["format"])
        seq = int(payload["sequence"])
    except (KeyError, TypeError, ValueError) as exc:
        raise SigningError("current payload missing format/sequence") from exc
    if fmt != 2 or seq <= 0:
        raise SigningError("current payload format must be 2 and sequence positive")
    channel = payload.get("channel")
    if channel not in CHANNELS:
        raise SigningError(f"current payload invalid channel {channel!r}")
    for key in ("arch", "platform", "abi", "snapshot", "release_sha256"):
        if not isinstance(payload.get(key), str) or not payload[key]:
            raise SigningError(f"current payload invalid {key}")
    if not SNAPSHOT_RE.fullmatch(payload["snapshot"]):
        raise SigningError("current payload invalid snapshot id")
    if not HEX64_RE.fullmatch(payload["release_sha256"]):
        raise SigningError("current payload invalid release_sha256")
    # Note: authorization is enforced by the verifier against the trust root.
    # make_channel_current only encodes and signs the requested payload; this
    # keeps negative tests (and external tooling) able to produce a pointer
    # that claims an unauthorized channel.
    fields = [
        ("format", "2"),
        ("channel", channel),
        ("arch", payload["arch"]),
        ("platform", payload["platform"]),
        ("abi", payload["abi"]),
        ("sequence", str(seq)),
        ("snapshot", payload["snapshot"]),
        ("release_sha256", payload["release_sha256"]),
    ]
    payload_bytes = ("\n".join(f"{k}={v}" for k, v in fields) + "\n").encode("utf-8")
    prefix = CURRENT_HEADER + payload_bytes
    r_hex, s_hex = sign_message(private_key, prefix)
    suffix = (
        f"alg={ALG}\n"
        f"key_id={private_key['key_id']}\n"
        f"r={r_hex}\n"
        f"s={s_hex}\n"
    ).encode("utf-8")
    return prefix + suffix


def parse_channel_current(data: bytes) -> dict[str, Any]:
    lines = _parse_lines(data, "current", 4096)
    if lines[0] != "ospkg-current-v2":
        raise SigningError("current: missing header")
    header_prefix = bytes([0])
    # Locate the signature fields after the signed payload block.
    payload_fields: dict[str, str] = {}
    sig_fields: dict[str, str] = {}
    sig_start_line: int | None = None
    for idx, line in enumerate(lines[1:], start=1):
        if "=" not in line:
            raise SigningError(f"current: malformed line {line!r}")
        k, v = line.split("=", 1)
        if sig_start_line is None and k in ("alg", "key_id", "r", "s"):
            sig_start_line = idx
        if sig_start_line is None:
            if k in payload_fields:
                raise SigningError(f"current: duplicate field {k!r}")
            payload_fields[k] = v
        else:
            if k in sig_fields or k not in ("alg", "key_id", "r", "s"):
                raise SigningError(f"current: unexpected signature field {k!r}")
            sig_fields[k] = v
    expected_payload = [
        "format", "channel", "arch", "platform", "abi", "sequence",
        "snapshot", "release_sha256",
    ]
    if list(payload_fields) != expected_payload:
        raise SigningError(f"current: payload fields must be {expected_payload}")
    if sig_start_line is None or set(sig_fields) != {"alg", "key_id", "r", "s"}:
        raise SigningError("current: missing signature fields")
    if sig_fields["alg"] != ALG:
        raise SigningError(f"current: unsupported alg {sig_fields['alg']!r}")
    if not KEY_ID_RE.fullmatch(sig_fields["key_id"]):
        raise SigningError("current: invalid key_id")
    if not HEX64_RE.fullmatch(sig_fields["r"]) or not HEX64_RE.fullmatch(sig_fields["s"]):
        raise SigningError("current: invalid r/s")
    if payload_fields["format"] != "2":
        raise SigningError("current: format must be 2")
    if payload_fields["channel"] not in CHANNELS:
        raise SigningError("current: invalid channel")
    if not re.fullmatch(r"[1-9][0-9]*", payload_fields["sequence"]):
        raise SigningError("current: invalid sequence")
    if not SNAPSHOT_RE.fullmatch(payload_fields["snapshot"]):
        raise SigningError("current: invalid snapshot id")
    if not HEX64_RE.fullmatch(payload_fields["release_sha256"]):
        raise SigningError("current: invalid release_sha256")
    signed_lines = lines[:sig_start_line]
    signed_bytes = ("\n".join(signed_lines) + "\n").encode("utf-8")
    payload = dict(payload_fields)
    payload["format"] = 2
    payload["sequence"] = int(payload["sequence"])
    return {
        "payload": payload,
        "alg": sig_fields["alg"],
        "key_id": sig_fields["key_id"],
        "r": sig_fields["r"],
        "s": sig_fields["s"],
        "signed_bytes": signed_bytes,
    }


def verify_channel_current(
    data: bytes,
    trust_keys: list[dict[str, Any]],
    expected_channel: str | None = None,
) -> dict[str, Any]:
    parsed = parse_channel_current(data)
    payload = parsed["payload"]
    if expected_channel is not None and payload["channel"] != expected_channel:
        raise SigningError(
            f"current channel {payload['channel']!r} does not match expected {expected_channel!r}"
        )
    key = next((k for k in trust_keys if k.get("key_id") == parsed["key_id"]), None)
    if key is None:
        raise SigningError(f"current: unknown key_id {parsed['key_id']!r}")
    if key.get("channel") != payload["channel"]:
        raise SigningError(
            f"current: key {key['key_id']!r} is authorized for {key.get('channel')!r}, "
            f"not {payload['channel']!r}"
        )
    if not verify_signature(
        key["public_key"], parsed["signed_bytes"], parsed["r"], parsed["s"]
    ):
        raise SigningError("current: signature verification failed")
    return {
        "payload": payload,
        "key_id": parsed["key_id"],
        "alg": parsed["alg"],
        "channel": key["channel"],
        "public_key": key["public_key"],
        "signed_bytes": parsed["signed_bytes"],
    }
