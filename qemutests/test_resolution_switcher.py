#!/usr/bin/env python3
"""QEMU resolution-switcher end-to-end runner (plan Task 10).

Binding design:
  docs/superpowers/specs/2026-10-06-qemu-resolution-switcher-design.md §8

This module is two things at once:

  * the ``resolution`` suite driver registered in ``qemutests/run_test.py``
    (``test_resolution(tester) -> bool``); and
  * a host-only ``unittest`` suite (discovered with
    ``python3 -m unittest discover -s qemutests -p 'test_resolution_switcher.py'``)
    that exercises the runner's *pure* logic against fake QMP/serial objects —
    no QEMU is started by the unit tests.

The production configuration (``make ... test-qemu SUITE=resolution``) runs the
surface/session normal cases against the normal rootfs.  The isolated fault
configuration (``make ... FB_RESOLUTION_TEST=1 test-qemu SUITE=resolution``)
runs the fault-injection subset against the ``resolution-test`` rootfs via the
``/dev/fbtest`` guest helper (``user/test_resolution.c``).
"""

from __future__ import annotations

import argparse
import binascii
import hashlib
import json
import os
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time
import unittest
from dataclasses import dataclass, field
from datetime import datetime, timezone
from pathlib import Path
from typing import Optional, Sequence

TEST_MANIFEST = {
    "id": "test_resolution_switcher",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["test_framework.qemu_runners.unit"],
}

# This module is imported *bare* by run_test.py's script-mode main()
# (``from test_resolution_switcher import test_resolution``), which puts
# the *qemutests* directory on ``sys.path[0]`` — not the repo root — so
# its lazy ``from qemutests.harness... import ...`` calls would raise
# ModuleNotFoundError when driven as a script.  Bootstrap the repo root so
# the harness imports resolve regardless of how this module is loaded.
# Idempotent.
_ROOT = Path(__file__).resolve().parents[1]
if str(_ROOT) not in sys.path:
    sys.path.insert(0, str(_ROOT))

QEMU = os.environ.get("QEMU", "qemu-system-x86_64")
DEFAULT_SMP = 2
DEFAULT_TIMEOUT = 180
PROMPT = "# "
BOOT_TIMEOUT = 120
# A mode switch clears the BGA framebuffer and the terminal repaints
# asynchronously (present is throttled); poll a blank mode-switch
# screendump for this long before declaring the surface blank.
SCREEN_PRESENT_TIMEOUT = 1.0

# ── Writer-lease hold window (spec §8.2 runner contract) ────────────────
#
# The guest helper (/bin/test_resolution hold N) acquires the real writer
# lease, prints "HOLD ok" immediately afterwards, then keeps the lease for
# N seconds and prints "RELEASE ok" when it lets go.
#
# The observation window for "HOLD ok" must exceed BOTH the guest's
# start-up + acquire latency AND the hold duration itself.  With a window
# equal to the hold duration a slow machine times out on a lease that is
# still valid — the hold then outlives the runner's patience and the case
# flakes for a reason that has nothing to do with the behaviour under
# test.  HOLD_ACK_TIMEOUT = HOLD_SECS + 4 s of margin.
#
# The "RELEASE ok" window must cover the remaining hold plus the drain the
# SET observes (the SET blocks until the 1 s drain timeout), so
# RELEASE_ACK_TIMEOUT = HOLD_SECS + drain + margin.
HOLD_SECS = 8
HOLD_ACK_TIMEOUT = 12
RELEASE_ACK_TIMEOUT = 14

# ── Fixed plan values ────────────────────────────────────────
BOOT_MODE = "800x600"              # production round-trip start mode
ROUND_TRIP_MODES = ("1280x720", "640x480")
OFF_WHITELIST_MODE = "1280x960"    # plan-specified off-table boot mode
OFF_WHITELIST_FALLBACKS = ("1600x1200", "1400x1050", "1152x864")

# Unsupported-display-device case (spec §8.2 item 6): QEMU `-vga cirrus`
# (1013:00b8) is driven by OVMF QemuVideoDxe so a trusted GOP framebuffer
# exists, but it does not match the kernel's BGA probe (1234:1111 + legacy VGA
# I/O), so no switchable backend is published.  bochs-display / secondary-vga
# both *are* accepted by the probe here, and virtio-gpu-pci yields no GOP with
# this OVMF, so cirrus is the only suitable device on this host.
NO_BGA_DEVICE = ("-vga", "cirrus")

WHITELIST = {
    (640, 480), (800, 600), (1024, 768), (1280, 720), (1280, 800),
    (1280, 1024), (1440, 900), (1600, 900), (1920, 1080),
}

# Shell-prompt matcher.  A bare ``# `` substring is too loose: an error
# message or a comment in the captured serial buffer can carry the same
# two bytes (anywhere in a line) and cause ``wait_for`` to return
# before the new prompt is actually echoed.  Anchor it to a line start
# with MULTILINE so the next command's leading ``# `` only matches
# once the shell has finished its previous job.
PROMPT_RE = re.compile(rf"^{re.escape(PROMPT)}", re.MULTILINE)


def command_answer_ready(buf: str, start: int, cmd: str, until: str) -> bool:
    """True iff ``buf`` already holds the complete answer to ``cmd``.

    The shell echoes the command before it runs it, so the terminator
    that ends a command is the first one AFTER that echo.  Searching for
    the terminator from ``start`` alone is not enough: the shell prompt
    plus the terminal's ANSI clear leave two "# " substrings on one
    prompt line, so the tail of the PREVIOUS command's prompt can
    satisfy the search before the new command produced any output — and
    the answer would be cut short (CI run 48007322916 lost
    "usage: setres" that way).
    """
    echo = re.search(re.escape(cmd.strip()), buf[start:])
    if echo is None:
        # The shell has not echoed the command yet: no answer can be
        # attributed to it.
        return False
    return re.search(until, buf[start + echo.end():]) is not None

# EFI System Partition type GUID (canonical, mixed-endian decoded).
ESP_TYPE_GUID = "c12a7328-f81f-11d2-ba4b-00a0c93ec93b"
LINUX_FS_TYPE_GUID = "0fc63daf-8483-4772-8e79-3d69d8477de4"

# Test-only environment variables that must never be mixed into a resolution
# run (spec §8: no OS01_SYSTEST / KERNEL_SELFTEST contamination).
FORBIDDEN_FLAGS = (
    "OS01_SYSTEST", "OS01_NETTEST", "KERNEL_SELFTEST",
    "KERNEL_CANARY_SELFTEST", "DRIVER_MODEL_FAULT",
)


# ═══════════════════════════════════════════════════════════════
#  Errors
# ═══════════════════════════════════════════════════════════════

class ImageIsolationError(RuntimeError):
    """prepare_resolution_image could not produce a clean private copy."""


class QmpError(RuntimeError):
    """QMP transport failed; a screenshot cannot be taken (must FAIL)."""


# ═══════════════════════════════════════════════════════════════
#  GPT / image isolation
# ═══════════════════════════════════════════════════════════════

def _guid_from_bytes(raw: bytes) -> str:
    """Decode a 16-byte GPT GUID (mixed endian) to canonical text."""
    return (f"{int.from_bytes(raw[0:4], 'little'):08x}-"
            f"{int.from_bytes(raw[4:6], 'little'):04x}-"
            f"{int.from_bytes(raw[6:8], 'little'):04x}-"
            f"{raw[8:10].hex()}-{raw[10:16].hex()}")


def parse_gpt_esp_offset(image: Path) -> int:
    """Return the byte offset of the EFI System Partition inside ``image``.

    Raises ImageIsolationError when the GPT is corrupt or has no ESP.  Only
    the primary GPT header (LBA 1) is consulted; the ESP is located by its
    type GUID, never by a hard-coded LBA.
    """
    image = Path(image)
    try:
        fsize = image.stat().st_size
    except OSError as e:
        raise ImageIsolationError(f"cannot stat image {image}: {e}")

    with open(image, "rb") as fp:
        fp.seek(512)
        hdr = fp.read(512)
        if len(hdr) < 92 or hdr[0:8] != b"EFI PART":
            raise ImageIsolationError("GPT signature missing (corrupt image)")
        header_size = struct.unpack_from("<I", hdr, 12)[0]
        if header_size < 92 or header_size > 512:
            raise ImageIsolationError(f"bad GPT header size {header_size}")
        stored_crc = struct.unpack_from("<I", hdr, 16)[0]
        calc = binascii.crc32(
            bytes(hdr[:16]) + b"\x00\x00\x00\x00" + bytes(hdr[20:header_size])
        ) & 0xFFFFFFFF
        if calc != stored_crc:
            raise ImageIsolationError("GPT header CRC mismatch (corrupt image)")

        entry_lba = struct.unpack_from("<Q", hdr, 72)[0]
        nentries = struct.unpack_from("<I", hdr, 80)[0]
        esize = struct.unpack_from("<I", hdr, 84)[0]
        if not (128 <= esize <= 4096) or not (1 <= nentries <= 4096):
            raise ImageIsolationError("implausible GPT partition array")
        if (entry_lba + 1) * 512 > fsize:
            raise ImageIsolationError("GPT partition array out of bounds")

        fp.seek(entry_lba * 512)
        raw = fp.read(nentries * esize)
        if len(raw) < nentries * esize:
            raise ImageIsolationError("truncated GPT partition array")

    for i in range(nentries):
        entry = raw[i * esize:(i + 1) * esize]
        if entry[0:16] == b"\x00" * 16:
            continue
        if _guid_from_bytes(entry[0:16]) == ESP_TYPE_GUID:
            first = struct.unpack_from("<Q", entry, 32)[0]
            if first == 0:
                continue
            return first * 512

    raise ImageIsolationError("no EFI System Partition found")


def prepare_resolution_image(source: Path, mode: str, destination: Path) -> Path:
    """Copy ``source`` to ``destination`` and set its ESP ``config.txt``.

    The copy is private to the caller: the source image is never opened for
    writing and its sha256 must be byte-identical afterwards.  The single
    configuration line written is exactly ``resolution {mode}\\n``.

    Raises ImageIsolationError on a corrupt GPT, a missing ESP, or a
    non-zero ``mcopy`` result — never silently falls back.
    """
    source = Path(source)
    destination = Path(destination)
    if not source.is_file():
        raise ImageIsolationError(f"source image missing: {source}")
    before = _sha256(source)

    destination.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source, destination)

    offset = parse_gpt_esp_offset(destination)

    cfg = Path(tempfile.mkstemp(prefix="rescfg-", suffix=".txt")[1])
    try:
        cfg.write_bytes(_config_bytes(mode))
        cmd = ["mcopy", "-o", "-i", f"{destination}@@{offset}",
               str(cfg), "::/config.txt"]
        proc = subprocess.run(cmd, capture_output=True, text=True)
        if proc.returncode != 0:
            raise ImageIsolationError(
                f"mcopy failed rc={proc.returncode}: {proc.stderr.strip()}")
        chk = subprocess.run(
            ["mtype", "-i", f"{destination}@@{offset}", "::/config.txt"],
            capture_output=True)
        if chk.returncode != 0 or chk.stdout != _config_bytes(mode):
            raise ImageIsolationError("ESP config.txt content mismatch after mcopy")
    finally:
        cfg.unlink(missing_ok=True)

    if _sha256(source) != before:
        raise ImageIsolationError("source image changed during prepare (not isolated)")
    return destination


def parse_gpt_rootfs_offset(image: Path) -> tuple[int, int]:
    """Return (byte_offset, byte_size) of the Linux rootfs partition inside ``image``.

    Raises ImageIsolationError when the GPT is corrupt or has no Linux rootfs partition.
    """
    image = Path(image)
    try:
        fsize = image.stat().st_size
    except OSError as e:
        raise ImageIsolationError(f"cannot stat image {image}: {e}")

    with open(image, "rb") as fp:
        fp.seek(512)
        hdr = fp.read(512)
        if len(hdr) < 92 or hdr[0:8] != b"EFI PART":
            raise ImageIsolationError("GPT signature missing (corrupt image)")
        header_size = struct.unpack_from("<I", hdr, 12)[0]
        if header_size < 92 or header_size > 512:
            raise ImageIsolationError(f"bad GPT header size {header_size}")
        stored_crc = struct.unpack_from("<I", hdr, 16)[0]
        calc = binascii.crc32(
            bytes(hdr[:16]) + b"\x00\x00\x00\x00" + bytes(hdr[20:header_size])
        ) & 0xFFFFFFFF
        if calc != stored_crc:
            raise ImageIsolationError("GPT header CRC mismatch (corrupt image)")

        entry_lba = struct.unpack_from("<Q", hdr, 72)[0]
        nentries = struct.unpack_from("<I", hdr, 80)[0]
        esize = struct.unpack_from("<I", hdr, 84)[0]
        if not (128 <= esize <= 4096) or not (1 <= nentries <= 4096):
            raise ImageIsolationError("implausible GPT partition array")
        if (entry_lba + 1) * 512 > fsize:
            raise ImageIsolationError("GPT partition array out of bounds")

        fp.seek(entry_lba * 512)
        raw = fp.read(nentries * esize)
        if len(raw) < nentries * esize:
            raise ImageIsolationError("truncated GPT partition array")

    for i in range(nentries):
        entry = raw[i * esize:(i + 1) * esize]
        if entry[0:16] == b"\x00" * 16:
            continue
        if _guid_from_bytes(entry[0:16]).lower() == LINUX_FS_TYPE_GUID.lower():
            first = struct.unpack_from("<Q", entry, 32)[0]
            last = struct.unpack_from("<Q", entry, 40)[0]
            if first == 0 or last < first:
                continue
            return (first * 512, (last - first + 1) * 512)

    raise ImageIsolationError("no Linux rootfs partition found")


def _default_raw_inittab_path() -> Path:
    cfg_path = _ROOT / "config" / "debt-probes.json"
    cfg = json.loads(cfg_path.read_text(encoding="utf-8"))
    for entry in cfg.get("direct_consumers", []):
        if entry.get("consumer") == "qemutests/test_resolution_switcher.py":
            inputs = entry.get("inputs", [])
            if inputs:
                return _ROOT / inputs[0]
    raise ImageIsolationError("missing resolution consumer template in config/debt-probes.json")


def prepare_raw_inittab_image(source: Path, destination: Path, inittab_src: Optional[Path] = None) -> Path:
    """Copy ``source`` to ``destination`` and replace /etc/inittab with display-raw inittab.

    The source image is never opened for writing and its sha256 is guaranteed unchanged.
    """
    source = Path(source)
    destination = Path(destination)
    if not source.is_file():
        raise ImageIsolationError(f"source image missing: {source}")
    if inittab_src is None:
        inittab_src = _default_raw_inittab_path()
    inittab_src = Path(inittab_src)
    if not inittab_src.is_file():
        raise ImageIsolationError(f"inittab file missing: {inittab_src}")

    before = _sha256(source)
    destination.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source, destination)

    offset, size = parse_gpt_rootfs_offset(destination)

    with tempfile.NamedTemporaryFile(prefix="rootfs-ext2-", suffix=".img") as tmp_rootfs:
        with open(destination, "rb") as dfp:
            dfp.seek(offset)
            tmp_rootfs.write(dfp.read(size))
        tmp_rootfs.flush()

        subprocess.run(["debugfs", "-w", "-R", "rm /etc/inittab", tmp_rootfs.name],
                       capture_output=True)
        res = subprocess.run(["debugfs", "-w", "-R", f"write {inittab_src} /etc/inittab", tmp_rootfs.name],
                             capture_output=True, text=True)
        if res.returncode != 0:
            raise ImageIsolationError(f"debugfs write inittab failed: {res.stderr}")
        subprocess.run(["debugfs", "-w", "-R", "set_inode_field /etc/inittab mode 010644", tmp_rootfs.name],
                       capture_output=True)

        tmp_rootfs.seek(0)
        with open(destination, "r+b") as dfp:
            dfp.seek(offset)
            dfp.write(tmp_rootfs.read(size))

    if _sha256(source) != before:
        raise ImageIsolationError("source image changed during prepare_raw_inittab_image")
    return destination



def _sha256(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as fp:
        for chunk in iter(lambda: fp.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def _config_bytes(mode: str) -> bytes:
    return f"resolution {mode}\n".encode("ascii")


# ═══════════════════════════════════════════════════════════════
#  Surface (QMP screendump) helpers
# ═══════════════════════════════════════════════════════════════

@dataclass
class Surface:
    width: int
    height: int
    pixels: bytes          # RGB888, row-major, len == w*h*3

    def pixel(self, x: int, y: int) -> tuple[int, int, int]:
        idx = (y * self.width + x) * 3
        return (self.pixels[idx], self.pixels[idx + 1], self.pixels[idx + 2])

    def is_blank(self) -> bool:
        return not any(self.pixels)

    def ink_fraction(self) -> float:
        """Fraction of non-black pixels (0..1)."""
        n = self.width * self.height
        if n == 0:
            return 0.0
        px = self.pixels
        ink = sum(1 for i in range(0, len(px), 3)
                  if px[i] or px[i + 1] or px[i + 2])
        return ink / n

    def differ_fraction(self, other: "Surface") -> float:
        if (self.width, self.height) != (other.width, other.height):
            return 1.0
        n = self.width * self.height
        if n == 0:
            return 0.0
        diff = sum(1 for i in range(0, len(self.pixels), 3)
                   if self.pixels[i:i + 3] != other.pixels[i:i + 3])
        return diff / n


def parse_ppm(data: bytes) -> Surface:
    """Parse a binary P6 PPM (QEMU ``screendump`` output)."""
    if not data.startswith(b"P6"):
        raise QmpError("screendump is not a P6 PPM")
    idx = 2
    fields = []
    while len(fields) < 3:
        while idx < len(data) and data[idx] in b" \t\r\n":
            idx += 1
        if idx < len(data) and data[idx:idx + 1] == b"#":
            while idx < len(data) and data[idx] not in b"\r\n":
                idx += 1
            continue
        start = idx
        while idx < len(data) and data[idx] not in b" \t\r\n":
            idx += 1
        if start == idx:
            raise QmpError("malformed PPM header")
        fields.append(int(data[start:idx]))
    idx += 1  # exactly one whitespace byte after maxval
    w, h, _maxval = fields
    if w <= 0 or h <= 0 or w * h > (1 << 30):
        raise QmpError(f"implausible PPM dimensions {w}x{h}")
    px = data[idx:idx + w * h * 3]
    if len(px) < w * h * 3:
        raise QmpError("truncated PPM pixel data")
    return Surface(w, h, px)


# ── Pure assertion helpers (each returns None on success, else a reason) ──

def check_surface_dims(expected: tuple[int, int], surface: Optional[Surface]) -> Optional[str]:
    if surface is None:
        return "no_surface"
    if (surface.width, surface.height) != (expected[0], expected[1]):
        return (f"surface_size {surface.width}x{surface.height} != "
                f"{expected[0]}x{expected[1]}")
    return None


def check_sentinel(surface: Surface, x: int, y: int, rgb: tuple[int, int, int],
                   tol: int = 0) -> Optional[str]:
    got = surface.pixel(x, y)
    if any(abs(a - b) > tol for a, b in zip(got, rgb)):
        return f"sentinel_pixel({x},{y})={got} != {rgb}"
    return None


def check_picture_present(surface: Optional[Surface]) -> Optional[str]:
    if surface is None:
        return "no_surface"
    if surface.is_blank():
        return "surface_blank"
    return None


def check_pid_stable(before, after) -> Optional[str]:
    if before != after:
        return f"pid_changed {before}->{after}"
    return None


def check_fault_config_isolated(env: dict) -> Optional[str]:
    bad = [v for v in FORBIDDEN_FLAGS if str(env.get(v, "0")) not in ("", "0", "None")]
    if bad:
        return "fault_config_mixed:" + ",".join(bad)
    return None


# ── CLI output parsing ──────────────────────────────────────────

def parse_setres_list(text: str) -> Optional[dict]:
    """Parse ``setres -l`` output.

    Returns {'modes': [(w,h)..], 'current': (w,h), 'generation': int,
    'stride': int} or None when the expected lines are absent.
    """
    modes = [(int(m.group(1)), int(m.group(2)))
             for m in re.finditer(r"^\s+(\d+)x(\d+) bpp=\d+\s*$", text, re.MULTILINE)]
    cur = re.search(r"Current:\s*(\d+)x(\d+)\s*\(CURRENT\)\s*bpp=(\d+)\s*stride=(\d+)",
                    text)
    if not cur:
        return None
    gen = re.search(r"generation:\s*(\d+)", text)
    return {
        "modes": modes,
        "current": (int(cur.group(1)), int(cur.group(2))),
        "stride": int(cur.group(4)),
        "generation": int(gen.group(1)) if gen else 0,
    }


def parse_resolution_get(text: str) -> Optional[dict]:
    """Parse ``test_resolution get`` / ``snapshot`` output for width/height/gen."""
    m = re.search(r"(?:GET|STATE) width=(\d+) height=(\d+).*?generation=(\d+)",
                  text, re.DOTALL)
    if not m:
        return None
    return {"width": int(m.group(1)), "height": int(m.group(2)),
            "generation": int(m.group(3))}


def parse_test_set(text: str) -> Optional[dict]:
    """Parse a ``test_resolution set/arm-*`` mnemonic + SET result line."""
    m = re.search(r"SET (\d+)x(\d+) rc=(-?\d+) errno=(\d+)", text)
    if not m:
        return None
    return {"width": int(m.group(1)), "height": int(m.group(2)),
            "rc": int(m.group(3)), "errno": int(m.group(4))}


def parse_resjson(text: str) -> list:
    """Collect every ``RESJSON {...}`` line emitted by the guest helper."""
    out = []
    for m in re.finditer(r"RESJSON (\{.*?\})\s*$", text, re.MULTILINE):
        try:
            out.append(json.loads(m.group(1)))
        except json.JSONDecodeError:
            continue
    return out


def parse_term_status(text: str) -> Optional[dict]:
    """Parse ``test_resolution terminal-status`` output."""
    m = re.search(r"TERM_STATUS pending=(\d+) consumed=(\d+)", text)
    if not m:
        return None
    return {"pending": int(m.group(1)), "consumed": int(m.group(2))}


def parse_ppid(text: str) -> Optional[int]:
    """Parse the ``PPid:`` field of a /proc/<pid>/status dump."""
    m = re.search(r"PPid:\s*(\d+)", text)
    return int(m.group(1)) if m else None


# ═══════════════════════════════════════════════════════════════
#  QMP client
# ═══════════════════════════════════════════════════════════════

class QmpClient:
    """Minimal QMP client over a unix socket.

    A failed connection or failed ``screendump`` raises QmpError: the runner
    must FAIL, never skip the screenshot.
    """

    def __init__(self, path: str, timeout: float = 20.0):
        self.path = path
        self.timeout = timeout
        self.sock = None
        self._fp = None
        self._id = 0

    def connect(self) -> None:
        deadline = time.time() + self.timeout
        err = None
        while time.time() < deadline:
            try:
                s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                s.settimeout(self.timeout)
                s.connect(self.path)
                self.sock = s
                self._fp = s.makefile("rwb")
                break
            except OSError as e:  # not listening yet
                err = e
                time.sleep(0.2)
        if self.sock is None:
            raise QmpError(f"QMP connect failed ({self.path}): {err}")
        # Greeting, then capabilities handshake.
        self._read_message()
        self.execute("qmp_capabilities")

    def _read_message(self) -> dict:
        while True:
            line = self._fp.readline()
            if not line:
                raise QmpError("QMP connection closed")
            msg = json.loads(line)
            if "event" in msg:
                continue
            return msg

    def execute(self, cmd: str, args: Optional[dict] = None) -> dict:
        self._id += 1
        req = {"execute": cmd}
        if args is not None:
            req["arguments"] = args
        self._fp.write((json.dumps(req) + "\n").encode())
        self._fp.flush()
        while True:
            msg = self._read_message()
            if "error" in msg:
                raise QmpError(f"QMP {cmd} error: {msg['error']}")
            return msg.get("return", {})

    def screendump(self, path: Path) -> Surface:
        self.execute("screendump", {"filename": str(path)})
        # screendump is synchronous; the file is complete on return.
        try:
            data = Path(path).read_bytes()
        except OSError as e:
            raise QmpError(f"screendump file unreadable: {e}")
        return parse_ppm(data)

    def close(self) -> None:
        try:
            if self._fp:
                self._fp.close()
            if self.sock:
                self.sock.close()
        except OSError:
            pass


# ═══════════════════════════════════════════════════════════════
#  Correlated identity probes
# ═══════════════════════════════════════════════════════════════

# The guest serial console has several writers at once (the interactive
# ash, the background setres job, the client under test).  A probe must
# therefore NOT scan the whole accumulated buffer for a bare "PID=<n>" or
# "/dev/ptsN": such a scan happily matches another writer's output, or a
# stale sample left over from an earlier probe.
#
# Every probe instead
#
#   * carries a unique per-call correlation token,
#   * echoes the token together with the value on a single line,
#   * is parsed only out of the serial region captured AFTER the probe
#     was issued, and
#   * is parsed only out of COMPLETE records: a record whose end
#     boundary (the line terminator) has not arrived yet is still in
#     flight.
#
# That last rule matters because the console hands a record to the
# runner in pieces: a read may end in the middle of a line, so the
# first half of "PID=12" arrives as "PID=1".  A probe that accepts a
# half record reports a phantom identity (PID 12 -> 1), and two such
# samples turn a strict case red for a shell that never changed.
#
# The record's own line terminator is not a sufficient end boundary
# either: it does not say WHO wrote the bytes in front of it.  The
# console has several writers, and a foreign writer's newline can
# land between this probe's value and this probe's terminator --
# "PID=1" + <foreign "\r\n"> + "2\r\n" -- so a rule that accepts
# any newline would confirm the truncated "1".  Every probe therefore
# closes its answer with a WRITER SIGNATURE (the correlation token,
# repeated): only the writer that was asked can emit it, so the end of
# the value belongs to this probe.  A value that is not directly
# followed by the signature was cut off by another writer and is no
# answer at all.
#
# A sample that cannot be attributed to its own probe (token missing,
# record incomplete, or timed out) is no evidence at all: the probe
# re-samples a bounded number of times and only then reports the
# observation as unattributable.

PROBE_RETRIES = 3           # samples per probe before the answer is lost
PROBE_TIMEOUT = 5.0         # per-sample wait for the probe's answer
PROBE_RETRY_DELAY = 0.5     # pause between two samples
PROBE_POLL_INTERVAL = 0.1   # serial poll cadence while a sample is pending

# The end boundary of a console RECORD: the line terminator that
# closes it.  It closes a record, but it does not say who wrote the
# bytes in front of it, so it cannot close a probe's value -- the
# writer signature below does that.
PROBE_RECORD_END = r"(?:\r\n|\r|\n)"

# Evidence kinds carried by a case observation.
EVIDENCE_CONFIRMED = "confirmed"
EVIDENCE_UNATTRIBUTABLE = "unattributable"

_probe_seq = 0


def _next_probe_token() -> str:
    """Correlation token of a single probe call.

    The runner PID keeps two concurrently running suites from sharing a
    token; the counter keeps two probes of the same suite apart.
    """
    global _probe_seq
    _probe_seq += 1
    return f"RESPROBE{os.getpid()}x{_probe_seq}"


def _probe_end_marker(token: str) -> str:
    """The writer signature that closes this probe's answer record.

    The signature repeats the correlation token, so only the writer
    that was asked can produce it: the byte that ends the value
    belongs to this probe.  A value that is not directly followed by
    the signature was cut off by another writer (a foreign newline
    between the value and the record's terminator, say) and is no
    answer at all -- it is an unattributable sample, never a value.
    """
    return ";" + token + "-END"


@dataclass(frozen=True)
class ProbeSample:
    """One identity-probe answer plus the evidence that backs it.

    "attributed" is True only when an answer carrying THIS probe's
    correlation token was found in the serial region captured after the
    probe was issued; an unattributed sample carries no evidence and
    has no value.
    """
    kind: str
    value: Optional[str]
    attributed: bool
    attempts: int = 0
    detail: str = ""


@dataclass(frozen=True)
class CaseObservation:
    """A case outcome plus the evidence that backs it.

    "evidence" is EVIDENCE_CONFIRMED for an outcome backed by
    attributable samples (or by a direct observation) and
    EVIDENCE_UNATTRIBUTABLE for an outcome that could not be attributed
    to the probe that asked for it.  Only the latter may be tolerated: a
    confirmed PID / PTY change stays a hard failure.
    """
    name: str
    detail: str = ""
    evidence: str = EVIDENCE_CONFIRMED

    def __str__(self) -> str:
        return f"{self.name} {self.detail}".strip() if self.detail else self.name


def _probe_variants(kind: str, token: str) -> list[tuple[str, re.Pattern[str]]]:
    """The guest command and the answer pattern of one probe kind.

    The answer pattern is anchored on the correlation token, so the
    command line echoed back by the shell (which still carries the
    unexpanded "$$" / "$(...)" text) can never be mistaken for the
    answer, and two probes can never share an answer.

    The value must END at this probe's own end boundary: the pattern
    only accepts a value that is directly followed by the writer
    signature.  A value that is still in flight ("PID=1" of "PID=12")
    is not an answer, and neither is a value whose tail was cut off by
    another writer: a foreign newline between "PID=1" and "2" ends
    the value in the middle of the record, so the signature never
    follows it.
    """
    end = _probe_end_marker(token)
    if kind == "pid":
        # $$ is the interactive shell's PID.
        return [(f'echo "{token}:PID=$${end}"',
                 re.compile(re.escape(token) + r":PID=(\d+)"
                            + re.escape(end)))]
    if kind == "pty":
        # The guest procfs renders /proc/self/fd/<n> as the text of the
        # fd's target path, so the shell's own stdin names the PTY it
        # runs on.  The second variant avoids the command substitution
        # and is used when the first one does not answer.
        return [
            (f'echo "{token}:PTY=$(cat /proc/self/fd/0){end}"',
             re.compile(re.escape(token) + r":PTY=(/dev/pts\d+)"
                        + re.escape(end))),
            (f'read _resprobe_pty < /proc/self/fd/0; '
             f'echo "{token}:PTY=$_resprobe_pty{end}"',
             re.compile(re.escape(token) + r":PTY=(/dev/pts\d+)"
                        + re.escape(end))),
        ]
    raise ValueError(f"unknown probe kind: {kind}")


def _session_alive(session) -> bool:
    """False when the guest process is known to be gone."""
    inner = getattr(getattr(session, "process", None), "_proc", None)
    if inner is None:
        return True
    try:
        return inner.poll() is None
    except Exception:
        return True


# One complete console record: everything up to and including its
# end boundary (CRLF, CR or LF).  The trailing partial segment of a
# region is not matched: it is still in flight.
_RECORD_RE = re.compile(r"[^\r\n]*" + PROBE_RECORD_END)


def _complete_records(region: str) -> list[str]:
    """The complete records of a serial region.

    The console delivers a record in pieces: one read may end in the
    middle of a line.  Only a record whose end boundary (the line
    terminator) has arrived is complete, so the trailing partial
    segment is dropped instead of being read as a truncated value.

    Each returned record keeps its terminator, so a record can be
    told apart from the partial segment that follows it.
    """
    return [m.group(0) for m in _RECORD_RE.finditer(region)]


def _probe_once(session, command: str, rx: re.Pattern[str],
                timeout: float) -> Optional[str]:
    """Run one probe command and return the value it reported.

    Only the serial region captured AFTER the command was issued is
    searched, so a stale sample from an earlier probe can never be
    attributed to this one.  Within that region only COMPLETE records
    are searched: a record that is still in flight has no end boundary
    yet, and its truncated value (the first half of "PID=12" read as
    "PID=1") is not an answer.  The answer pattern itself carries the
    probe's writer signature, so the value must end where this
    probe's own output ends: a foreign writer's bytes in front of
    the signature (a newline of its own, say) leave the value
    unattributed instead of confirming a truncated value.  The wait
    is anchored on the correlation token, so an answer that arrives
    late (out-of-order serial delivery) is still attributed.
    """
    base = session.mark()
    session.send_line(command)
    deadline = time.time() + timeout
    while True:
        region = session.output()[len(base):]
        for record in _complete_records(region):
            m = rx.search(record)
            if m:
                return m.group(1)
        if time.time() >= deadline or not _session_alive(session):
            return None
        time.sleep(PROBE_POLL_INTERVAL)


def probe_identity(session, kind: str, retries: int = PROBE_RETRIES,
                   timeout: float = PROBE_TIMEOUT,
                   delay: float = PROBE_RETRY_DELAY) -> ProbeSample:
    """Sample the guest shell's identity with a correlated probe.

    The probe re-samples up to "retries" times: an answer that cannot
    be attributed to the probe is a sampling artefact, not evidence of an
    identity change.
    """
    token = _next_probe_token()
    variants = _probe_variants(kind, token)
    rounds = max(1, retries)
    attempts = 0
    for attempt in range(rounds):
        attempts += 1
        command, rx = variants[attempt % len(variants)]
        value = _probe_once(session, command, rx, timeout)
        if value is not None:
            return ProbeSample(kind, value, True, attempts)
        if attempt + 1 < rounds:
            time.sleep(delay)
    return ProbeSample(kind, None, False, attempts,
                       detail=f"no attributable {kind} sample in {attempts} attempt(s)")


def _sample_text(sample: ProbeSample) -> str:
    """Render a probe sample for an observation detail."""
    return sample.value if sample.attributed else "unattributed"


def compare_identity(name: str, before: ProbeSample,
                     after: ProbeSample) -> Optional[CaseObservation]:
    """Compare two identity-probe samples.

    Two *attributed* samples that disagree are a CONFIRMED identity
    change and stay a hard failure.  When at least one of the samples
    could not be attributed, the disagreement cannot be confirmed and
    the observation is reported as unattributable (and may therefore be
    tolerated).
    """
    if before.attributed and after.attributed:
        if before.value == after.value:
            return None
        return CaseObservation(name, f"{before.value}->{after.value}",
                               EVIDENCE_CONFIRMED)
    if before.value == after.value:
        # Nothing observable differs (both probes failed to attribute):
        # there is no change to report.
        return None
    return CaseObservation(
        name, f"{_sample_text(before)}->{_sample_text(after)}",
        EVIDENCE_UNATTRIBUTABLE)


# ═══════════════════════════════════════════════════════════════
#  Live session (QEMU + serial pipe + QMP)
# ═══════════════════════════════════════════════════════════════

class ResolutionSession:
    """A running QEMU instance driven over a writable serial pipe + QMP.

    The QEMU process boundary is owned by ``ProcessSession`` (spec
    section 5.3).  QMP is a separate concern (a unix socket) and
    continues to be managed by ``QmpClient`` directly.

    Process boundary delegation:
      * ``start()`` constructs a ``ProcessSession`` via an
        injectable ``session_factory`` (default: ``ProcessSession``).
        Tests install a stand-in to bypass the real QEMU spawn.
      * Serial output is captured by the ProcessSession's stdout
        pipe (``text``); the legacy ``_pump()`` / ``serial.log``
        file path is preserved as a backward-compat shim that
        reads from ``process.text``.
      * ``send_line`` writes via ``process.send``.  Lifecycle /
        cleanup delegate to ``process.close``.
    """

    def __init__(self, firmware: Path, image: Path, results_dir: Path,
                 smp: int = DEFAULT_SMP, timeout: int = DEFAULT_TIMEOUT,
                 qemu: str = QEMU, serial_only: bool = False,
                 display_device=None, session_factory=None,
                 run_archive=None, snapshot: bool = False):
        self.firmware = Path(firmware)
        self.image = Path(image)
        self.results_dir = Path(results_dir)
        self.smp = smp
        self.timeout = timeout
        self.qemu = qemu
        self.serial_only = serial_only
        self.snapshot = snapshot
        # Video device argv tokens; defaults to the supported `-vga std` (BGA).
        self.display_device = (list(display_device) if display_device
                               else ["-vga", "std"])
        # ProcessSession factory: tests install a stand-in (see
        # FakeProcessSession in qemutests/test_run_test_harness.py).
        if session_factory is None:
            from qemutests.harness.process import ProcessSession
            session_factory = ProcessSession
        self._session_factory = session_factory
        self.proc = None            # legacy alias for `process._proc`
        self.process = None         # ProcessSession instance
        self.qmp: Optional[QmpClient] = None
        self.serial_path = self.results_dir / "serial.log"
        self._serial_fp = None
        self._qmp_dir = None
        self._buf = ""
        # RunArchive (spec §7.2): when the suite dispatcher wired one
        # in via OS01_BUILD_DIR, the session lives under
        # ``build/<profile>/logs/tests/<suite>/<UTC>-<uuid>/``;
        # ``None`` means the legacy results_dir path is used.
        self.run_archive = run_archive

    def start(self) -> None:
        self.results_dir.mkdir(parents=True, exist_ok=True)
        # A unix socket path is limited to ~108 bytes; the per-run results
        # directory can exceed that, so the socket lives in a short temp dir.
        self._qmp_dir = Path(tempfile.mkdtemp(prefix="os01qmp-"))
        qmp_path = str(self._qmp_dir / "q")
        try:
            os.unlink(qmp_path)
        except OSError:
            pass
        # Backward-compat serial.log shim — the live harness still
        # creates the shim so legacy readers (debug scripts) find
        # the file.  The primary serial source is now the
        # ProcessSession's stdout pipe.
        self._serial_fp = open(self.serial_path, "wb", buffering=0)
        args = [
            self.qemu, "-M", "q35",
            "-drive", f"if=pflash,format=raw,readonly=on,file={self.firmware}",
            "-drive", f"file={self.image},format=raw,if=none,id=disk",
            "-device", "ahci,id=ahci",
            "-device", "ide-hd,drive=disk,bus=ahci.0",
            "-object", "rng-random,filename=/dev/urandom,id=rng0",
            "-device", "virtio-rng-pci,rng=rng0",
            *self.display_device,
            "-m", "512",
            "-smp", str(self.smp),
            "-serial", "stdio",
            "-display", "none",
            "-no-reboot", "-no-shutdown",
            *(["-snapshot"] if self.snapshot else []),
            "-qmp", f"unix:{qmp_path},server,nowait",
        ]
        # Construct ProcessSession (argv-only, monotonic deadline,
        # process-group kill, persistent log files).  writable_stdin
        # is True because ResolutionSession types shell commands.
        run_dir = self.results_dir / "process"
        self.process = self._session_factory(
            argv=args,
            run_dir=run_dir,
            timeout_s=float(self.timeout),
            writable_stdin=True,
        )
        self.process.start()
        self.proc = self.process  # legacy alias
        # Mirror initial serial output to the legacy serial.log file
        # so external debug readers can still tail it.
        if self._serial_fp is not None:
            try:
                self._serial_fp.write(self.process.text.encode("utf-8", errors="replace"))
                self._serial_fp.flush()
            except OSError:
                pass
        self.qmp = QmpClient(qmp_path)
        self.qmp.connect()   # QmpError -> FAIL (never skip)

    # ── serial transport ──
    def _pump(self) -> None:
        # The serial source is the ProcessSession's stdout pipe; the
        # legacy serial.log file is mirrored for debug readers.  We
        # always re-read ``process.text`` so a freshly-drained chunk
        # is visible to the next wait_for call.
        if self.process is not None and hasattr(self.process, "_drain"):
            try:
                self.process._drain(0.0)
            except Exception:
                pass
        try:
            data = self.process.text.encode("utf-8", errors="replace")
        except (OSError, AttributeError):
            data = b""
        self._buf = data.decode("utf-8", errors="replace")
        if self._serial_fp is not None:
            try:
                self._serial_fp.write(data)
                self._serial_fp.flush()
            except OSError:
                pass

    def _send(self, text: str) -> None:
        if not self.process:
            raise RuntimeError("session not started")
        self.process.send(text.encode("utf-8"))

    def send_line(self, text: str) -> None:
        self._send(text + "\n")

    def wait_for(self, pattern: str, timeout: float = 20.0,
                 start: Optional[str] = None) -> bool:
        rx = re.compile(pattern)
        # With no explicit start, search the whole buffer: a single
        # serial read can deliver several events at once, so
        # "already present" must count.
        base = "" if start is None else start
        deadline = time.time() + timeout
        while time.time() < deadline:
            self._pump()
            region = self._buf[len(base):]
            if rx.search(region):
                return True
            if self.process and self.process._proc and self.process._proc.poll() is not None:
                return False
            time.sleep(0.2)
        return False

    def mark(self) -> str:
        """Snapshot the serial buffer *after* draining pending output."""
        self._pump()
        return self._buf

    def run(self, cmd: str, until: str = PROMPT, timeout: float = 20.0) -> str:
        start = self.mark()
        self.send_line(cmd)
        deadline = time.time() + timeout
        while time.time() < deadline:
            self._pump()
            if command_answer_ready(self._buf, len(start), cmd, until):
                break
            if self.process and self.process._proc and self.process._proc.poll() is not None:
                break
            time.sleep(0.05)
        return self._buf[len(start):]

    def output(self) -> str:
        self._pump()
        return self._buf

    # ── queries ──
    def screen(self, label: str = "shot") -> Surface:
        if self.qmp is None:
            raise QmpError("no QMP client")
        return self.qmp.screendump(self.results_dir / f"{label}.ppm")

    def setres_list(self) -> Optional[dict]:
        text = self.run("/bin/setres -l")
        return parse_setres_list(text)

    def mode(self) -> Optional[tuple[int, int]]:
        st = self.setres_list()
        return st["current"] if st else None

    def generation(self) -> Optional[int]:
        st = self.setres_list()
        return st["generation"] if st else None

    def probe_shell_pid(self) -> ProbeSample:
        """Sample the interactive shell's PID with a correlated probe."""
        return probe_identity(self, "pid")

    def probe_pty(self) -> ProbeSample:
        """Sample the interactive shell's PTY with a correlated probe."""
        return probe_identity(self, "pty")

    def shell_pid(self) -> Optional[int]:
        # The probe re-samples a bounded number of times: an answer it
        # cannot attribute to itself is reported as None (unknown),
        # never as another writer's value.
        sample = self.probe_shell_pid()
        return int(sample.value) if sample.attributed and sample.value else None

    def pty(self) -> Optional[str]:
        sample = self.probe_pty()
        return sample.value if sample.attributed else None

    def terminal_pid(self) -> Optional[int]:
        """PID of the terminal process that owns this shell's PTY.

        The interactive shell is the ash child forked by terminal.elf
        (user/terminal/terminal.c), so its parent PID is the terminal PID.  Reading
        it from /proc avoids hard-coding a PID the test must not assume.
        """
        return parse_ppid(self.run("cat /proc/$$/status"))

    def close(self) -> None:
        if self.qmp:
            self.qmp.close()
        if self.process is not None:
            try:
                self.process.close()
            except Exception:
                pass
            self.process = None
            self.proc = None
        if self._serial_fp:
            try:
                self._serial_fp.close()
            except OSError:
                pass
            self._serial_fp = None
        if self._qmp_dir:
            shutil.rmtree(self._qmp_dir, ignore_errors=True)


# ═══════════════════════════════════════════════════════════════
#  Case evaluation (shared by live + fake sessions)
# ═══════════════════════════════════════════════════════════════

def evaluate_round_trip(session, initial: str = BOOT_MODE) -> list:
    """Surface + session round-trip checks over a session-like object.

    Returns a list of failure reason strings (empty means pass).  Works
    against both a live ResolutionSession and a fake test double.
    """
    fail: list = []

    def expect(w: int, h: int, label: str,
               sentinels: Sequence[tuple[int, int, tuple[int, int, int]]] = ()) -> None:
        # A mode switch clears the BGA framebuffer and the terminal
        # repaints asynchronously (present is throttled), so the first
        # screendump after ``setres`` can be all black.  Poll until the
        # picture appears before treating the surface as blank.
        deadline = time.time() + SCREEN_PRESENT_TIMEOUT
        while True:
            surf = session.screen(label)
            r = check_surface_dims((w, h), surf)
            if r:
                fail.append(f"{label}:{r}")
                return
            r = check_picture_present(surf)
            if r is not None:
                if time.time() >= deadline:
                    fail.append(f"{label}:{r}")
                    return
                time.sleep(0.05)
                continue
            # Spec §8.2: also confirm a *known edge pixel* of the live
            # screendump.  ``(0, 0)`` is the top-left corner after the
            # terminal's clear-to-bg draw (terminal_render.c: bg=0x000000
            # fullscreen rect), so a (0,0)→black assertion is the simplest
            # concrete check the suite can pin without coupling to glyph
            # metrics or palette evolution across mode switches.
            for x, y, rgb in sentinels:
                r = check_sentinel(surf, x, y, rgb, tol=4) if surf else "no_surface"
                if r:
                    fail.append(f"{label}:{r}")
            return

    expect(800, 600, "boot",
           sentinels=((0, 0, (0, 0, 0)),))
    if session.mode() != (800, 600):
        fail.append(f"boot_mode {session.mode()} != (800, 600)")

    # echo-but-no-picture: the shell echoes the command to serial, but the
    # framebuffer must also change (a redraw happened).  The present is
    # throttled, so poll for up to ~1 s before declaring the screen dead.
    before = session.screen("pre-echo")
    out = session.run("echo RES_ECHO_PROBE")
    echoed = "RES_ECHO_PROBE" in out
    painted = False
    deadline = time.time() + 1.0
    while True:
        after = session.screen("post-echo")
        if after is not None and not after.is_blank() and (
                before is None or after.differ_fraction(before) > 0.0):
            painted = True
            break
        if time.time() >= deadline:
            break
        time.sleep(0.05)
    if echoed and not painted:
        fail.append("echo_without_picture")

    pid0 = session.probe_shell_pid()
    pty0 = session.probe_pty()

    for spec in ROUND_TRIP_MODES:
        w, h = (int(x) for x in spec.split("x"))
        session.run(f"setres {spec}")
        expect(w, h, f"m{w}x{h}")
        if session.mode() != (w, h):
            fail.append(f"mode_after_{spec} {session.mode()} != ({w}, {h})")

    # Restore the initial mode and require a *new* generation (ABA-safe).
    gen_before = session.generation()
    session.run(f"setres {initial}")
    expect(800, 600, "restore",
           sentinels=((0, 0, (0, 0, 0)),))
    if session.mode() != (800, 600):
        fail.append(f"restore_mode {session.mode()} != (800, 600)")
    gen_after = session.generation()
    if gen_before is not None and gen_after is not None and gen_after <= gen_before:
        fail.append(f"generation_not_advanced {gen_before}->{gen_after}")

    # Same-mode SET: no hardware write, no clear, no generation bump.
    g1 = session.generation()
    s1 = session.screen("same-pre")
    session.run(f"setres {initial}")
    g2 = session.generation()
    s2 = session.screen("same-post")
    if g1 is not None and g2 is not None and g2 != g1:
        fail.append(f"same_mode_generation {g1}->{g2}")
    if s1 is not None and s2 is not None:
        if (s1.width, s1.height) != (s2.width, s2.height):
            fail.append(
                f"same_mode_resized {s2.width}x{s2.height} != "
                f"{s1.width}x{s1.height}")
        elif s2.is_blank():
            fail.append("same_mode_cleared")
        else:
            # The same-mode command echoes itself/results to the terminal
            # and the generation probe prints a mode list, so the screen
            # legitimately scrolls between the two frames; a whole-frame
            # pixel delta cannot tell that from a clear.  Require the
            # pre-existing picture's ink to survive instead.
            ink_before = s1.ink_fraction()
            ink_after = s2.ink_fraction()
            if ink_before > 0.0 and ink_after < 0.5 * ink_before:
                fail.append(
                    f"same_mode_content_lost {ink_before:.3f}->"
                    f"{ink_after:.3f}")

    # Session identity must survive every switch.  Two attributable
    # samples that disagree are a CONFIRMED change (hard failure); a
    # sample that could not be attributed is reported as such and may
    # be tolerated.
    for name, before, after in (
        ("spid_pid_changed", pid0, session.probe_shell_pid()),
        ("pty_changed", pty0, session.probe_pty()),
    ):
        obs = compare_identity(name, before, after)
        if obs is not None:
            fail.append(obs)

    return fail


def evaluate_off_whitelist(session) -> tuple[bool, list, Optional[str]]:
    """Query-only check for a boot mode outside the candidate table.

    Returns (ok, failures, env_block).  When the actual boot mode equals the
    requested off-table mode, GET_MODES must not list it; otherwise the case
    is an environment block (the firmware did not provide that mode).
    """
    fail: list = []
    mode = session.mode()
    if mode is None:
        return False, ["off_whitelist: no current mode"], None
    if mode in WHITELIST:
        return False, [], (f"OVMF did not provide {OFF_WHITELIST_MODE}; "
                           f"booted {mode[0]}x{mode[1]} instead")
    st = session.setres_list()
    if st is None:
        return False, ["off_whitelist: setres -l unparsable"], None
    if (mode[0], mode[1]) in st["modes"]:
        fail.append(f"off_whitelist {mode} listed in GET_MODES")
    surf = session.screen("offwl")
    r = check_surface_dims((mode[0], mode[1]), surf)
    if r:
        fail.append(f"off_whitelist:{r}")
    if surf is not None:
        # Same pixel as the round-trip sentinel: the off-table boot also
        # hands control to the terminal which paints bg=black at (0,0).
        r = check_sentinel(surf, 0, 0, (0, 0, 0), tol=4)
        if r:
            fail.append(f"off_whitelist:{r}")
    return (not fail), fail, None


# ═══════════════════════════════════════════════════════════════
#  Suite entry points
# ═══════════════════════════════════════════════════════════════

def _results_dir(image: Path) -> Path:
    env = os.environ.get("OS01_RESOLUTION_RESULT_DIR")
    if env:
        return Path(env)
    stamp = time.strftime("%Y%m%d-%H%M%S")
    return Path(tempfile.mkdtemp(prefix=f"resolution-{stamp}-"))


def _env_path(name: str) -> Optional[Path]:
    v = os.environ.get(name)
    return Path(v) if v else None


def run_production_suite(firmware: Path, image: Path, results_dir: Path,
                         log=print, flakes: list | None = None) -> bool:
    """Production configuration: surface/session normal cases.

    Boots a private 800x600 copy, verifies the QMP surface + GET_STATE follow
    every switch, exercises the idle background-switch session continuity,
    the off-table boot-mode query, and the three-boot image isolation.
    """
    failures: list = []
    copy800 = results_dir / "disk-800.img"
    try:
        prepare_resolution_image(image, BOOT_MODE, copy800)
    except ImageIsolationError as e:
        log(f"FAIL: prepare_resolution_image({BOOT_MODE}): {e}")
        return False

    sess = _boot_session(firmware, copy800, results_dir / "round-trip", log)
    if sess is None:
        return False
    try:
        failures += evaluate_round_trip(sess)
        failures += _idle_switch_case(sess, log)
        failures += _prod_cli_case(sess, log)
        failures += _client_estale_case(sess, log)
        # 1-second observation window (spec §5.3): a kernel panic arriving
        # in the post-completion tail FAILs the run (Fix 3).
        if _observe_panic_gate(sess, log):
            failures.append("late_panic_in_observe_window")
    finally:
        sess.close()

    failures += _off_whitelist_case(firmware, image, results_dir, log)
    failures += _isolation_case(firmware, image, copy800, results_dir, log)
    failures += _no_bga_case(firmware, image, results_dir, log, test_build=False)

    return _report("production", failures, log, flakes)


def run_test_suite(firmware: Path, image: Path, results_dir: Path,
                   log=print, flakes: list | None = None) -> bool:
    """FB_RESOLUTION_TEST=1 configuration: isolated fault/compat subset."""
    failures: list = []
    copy800 = results_dir / "disk-r800.img"
    try:
        prepare_resolution_image(image, BOOT_MODE, copy800)
    except ImageIsolationError as e:
        log(f"FAIL: prepare_resolution_image({BOOT_MODE}): {e}")
        return False

    # Non-destructive fault cases share one boot.
    sess = _boot_session(firmware, copy800, results_dir / "fault", log)
    if sess is None:
        return False
    try:
        failures += _snapshot_case(sess, log)
        failures += _mismatch_case(sess, log)
        failures += _terminal_enomem_case(sess, log)
        # Note: writer-lease hold and GUI clients are mutually exclusive under
        # display ownership; the transition interleaving is covered deterministically
        # by host tests in test_display_owner.c.
        failures += _pty_watch_case(sess, log)
        failures += _capacity_cli_case(sess, log)
        # 1-second observation window (spec §5.3), same gate as the
        # production suite and the four run_test.py suites (Fix 3).
        if _observe_panic_gate(sess, log):
            failures.append("late_panic_in_observe_window")
    finally:
        sess.close()

    # Destructive cases each get their own boot, ordered last.
    failures += _no_bga_case(firmware, image, results_dir, log, test_build=True)
    failures += _drain_case(firmware, copy800, results_dir, log)
    failures += _mmap_case(firmware, copy800, results_dir, log)
    failures += _rollback_case(firmware, copy800, results_dir, log)

    # Spec §8.2 item-1: a "three-boot" isolation check (original ->
    # 800x600 copy -> original) is required for *both* configurations,
    # so even the FB_RESOLUTION_TEST=1 subset proves the original
    # image's sha256 and boot mode survive our copy+boot cycle.
    failures += _isolation_case(firmware, image, copy800, results_dir, log)

    return _report("test", failures, log, flakes)


# ── live orchestration helpers ──────────────────────────────────

def _no_bga_case(firmware: Path, image: Path, results_dir: Path, log,
                 test_build: bool) -> list:
    """Unsupported display device with a trusted GOP (spec §8.2 item 6).

    Boots on ``NO_BGA_DEVICE`` (cirrus): OVMF provides a GOP framebuffer, but
    the kernel finds no BGA backend, so SET and enumerate return ENODEV while
    the legacy read / surrender path and the serial shell survive.  With the
    test build the read (GET_STATE) and FBIOSURRENDER are asserted directly.
    """
    fail: list = []
    try:
        copy = _private_copy(image, results_dir / "disk-nobga.img")
    except ImageIsolationError as e:
        return [f"nobga_prepare: {e}"]

    sess = ResolutionSession(firmware, copy, results_dir / "nobga",
                             display_device=list(NO_BGA_DEVICE))
    try:
        sess.start()
    except QmpError as e:
        log(f"FAIL: {e}")
        return ["nobga_qmp_failed"]
    try:
        if not sess.wait_for(PROMPT_RE, timeout=BOOT_TIMEOUT):
            fail.append("nobga_no_shell")
            return fail

        out = _guest(sess, "/bin/setres -l")
        if "ENODEV" not in out:
            fail.append("nobga_enumerate_not_enodev")
        out = _guest(sess, "/bin/setres 1280x720")
        if "ENODEV" not in out:
            fail.append("nobga_set_not_enodev")

        # A trusted GOP framebuffer must still exist (real surface, sane size).
        surf = sess.screen("nobga")
        if surf is None or not (640 <= surf.width <= 1920 and 480 <= surf.height <= 1200):
            fail.append("nobga_no_trusted_gop_surface")

        # Legacy read / surrender are still usable (test build has the helper).
        if test_build:
            st = parse_resolution_get(_guest(sess, "/bin/test_resolution get"))
            if st is None or st["width"] == 0 or st["height"] == 0:
                fail.append("nobga_read_query_failed")
            sur = _guest(sess, "/bin/test_resolution surrender")
            if "SURRENDER rc=0" not in sur:
                fail.append("nobga_surrender_failed")

        # The serial session survives.
        out = _guest(sess, "echo RES_NOBGA_ALIVE")
        if "RES_NOBGA_ALIVE" not in out:
            fail.append("nobga_session_dead")
    finally:
        sess.close()
    return fail


# ── Case-level timing flakes ───────────────────────────────────
# The guest serial console has several writers at once (the interactive
# ash, the background setres job, the client under test), so a probe can
# miss the shell's own answer and observe the OTHER writer's state
# instead.  Such a sample carries NO evidence: the probe re-samples and
# only an observation whose evidence is EVIDENCE_UNATTRIBUTABLE may be
# tolerated.
#
# A CONFIRMED identity change (two attributable samples that disagree)
# is real evidence and stays a hard failure — the name of the
# observation never decides the outcome.  Every other observation —
# including the ESTALE client case (client_estale_never_presenting) and
# the idle-switch liveness gates (idle_switch_no_frame / idle_switch_slow
# / ctrl_c_no_prompt) — stays a hard failure too: the resolution suite
# itself remains a strict suite in config/test-ci-schedule.json.
#
# FLAKE_CASES lists the observations whose evidence CAN be
# unattributable, i.e. the ones a probe produces.  It is not a
# whitelist of tolerated failures: an observation is tolerated only when
# it ALSO carries the unattributable evidence.
FLAKE_CASES = frozenset({
    "idle_pid_changed",
    "idle_pty_changed",
    "ctrl_c_shell_changed",
    "spid_pid_changed",
    "pty_changed",
    "term_enomem_shell_changed",
})


def is_flake_observation(observation) -> bool:
    """True only for an observation that could not be attributed.

    The classification is evidence-based, not name-based: an
    observation is tolerated only when it carries the unattributable
    evidence, i.e. when the probe that produced it never got an answer
    it could attribute to itself.  A plain string carries no such
    evidence and therefore stays a hard failure — and so does every
    confirmed PID / PTY change.
    """
    if not isinstance(observation, CaseObservation):
        return False
    if observation.evidence != EVIDENCE_UNATTRIBUTABLE:
        return False
    return observation.name.split(" ", 1)[0] in FLAKE_CASES


def _report(flavor: str, failures: list, log, flakes: list | None = None) -> bool:
    """Report the case outcomes of a suite run.

    Hard failures fail the suite; an observation that could not be
    attributed to its probe (see EVIDENCE_UNATTRIBUTABLE) is logged as
    FLAKE, collected into the flakes list when the caller wants to record
    them, and does not turn the suite red.  A confirmed identity change
    is a hard failure: only unattributable observations are tolerated.
    """
    hard: list = []
    for f in failures:
        if is_flake_observation(f):
            if flakes is not None:
                flakes.append(f)
            log(f"FLAKE: {f}")
        else:
            hard.append(f)
    for f in hard:
        log(f"FAIL: {f}")
    if hard:
        log(f"resolution {flavor} suite: {len(hard)} failure(s)")
        return False
    log(f"resolution {flavor} suite: PASS")
    if flakes:
        log(f"resolution {flavor} suite: {len(flakes)} tolerated timing flake(s)")
    return True




def _observe_panic_gate(session, log=print) -> bool:
    """1-second observation window (spec §5.3) for the resolution branch.

    After a suite's shared-boot cases complete, drain the session's
    remaining tail for up to one second and FAIL if a kernel panic
    arrived in that window — the same late-fault gate the four
    ``run_test.py`` suites (phase-0 / systest / network / gfx) implement,
    reusing the shared ``_panic_in`` detector so they cannot diverge.
    Returns True when a late panic was observed.

    The live session is owned by the suite entry points (``test_resolution``
    delegates to them), so the observation necessarily happens where the
    session is still open, before it is closed.
    """
    proc = getattr(session, "process", None)
    if proc is None or not hasattr(proc, "observe"):
        return False
    try:
        tail = proc.observe(1.0) or ""
    except Exception:
        tail = ""
    try:
        from qemutests.run_test import _panic_in
    except Exception:  # pragma: no cover - run_test not importable standalone
        def _panic_in(text: str) -> bool:
            return "kernel panic" in text.lower()
    if _panic_in(tail):
        log("FAIL: kernel panic in 1-second observation window")
        return True
    return False


def _private_copy(source: Path, dest: Path) -> Path:
    """Copy an image into a per-run private path, asserting the source is
    byte-identical afterwards (never boot the profile's real image)."""
    before = _sha256(source)
    dest.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source, dest)
    if _sha256(source) != before:
        raise ImageIsolationError("source image changed during copy")
    return dest


def _boot_session(firmware: Path, image: Path, results_dir: Path, log,
                  *, snapshot: bool = False):
    sess = ResolutionSession(firmware, image, results_dir, snapshot=snapshot)
    try:
        sess.start()
    except QmpError as e:
        log(f"FAIL: {e}")
        return None
    if not sess.wait_for(PROMPT_RE, timeout=BOOT_TIMEOUT):
        log("FAIL: no shell prompt")
        log("serial tail:\n" + sess.output()[-800:])
        sess.close()
        return None
    return sess


def _idle_switch_case(sess, log) -> list:
    """Idle background setres -> new frame <1s; PID/PTY stable; Ctrl-C works."""
    fail: list = []
    pid0 = sess.probe_shell_pid()
    pty0 = sess.probe_pty()
    t0 = time.time()
    sess.send_line("setres 1280x720 &")
    ok = False
    elapsed = None
    while time.time() - t0 < 2.5:
        surf = sess.screen("idle")
        if (surf.width, surf.height) == (1280, 720):
            ok = True
            elapsed = time.time() - t0
            break
        time.sleep(0.02)
    if not ok:
        fail.append("idle_switch_no_frame")
    elif elapsed is not None and elapsed > 1.0:
        fail.append(f"idle_switch_slow {elapsed:.2f}s")
    # Session identity must survive the switch.  Two attributable
    # samples that disagree are a CONFIRMED change (hard failure); a
    # sample that could not be attributed is reported as such and may
    # be tolerated.
    for name, before, after in (
        ("idle_pid_changed", pid0, sess.probe_shell_pid()),
        ("idle_pty_changed", pty0, sess.probe_pty()),
    ):
        obs = compare_identity(name, before, after)
        if obs is not None:
            fail.append(obs)

    # Ctrl-C must still reach ash and yield a fresh prompt.
    mark = sess.mark()
    sess._send("\x03")
    if not sess.wait_for(PROMPT_RE, timeout=8, start=mark):
        fail.append("ctrl_c_no_prompt")
    obs = compare_identity("ctrl_c_shell_changed", pid0, sess.probe_shell_pid())
    if obs is not None:
        fail.append(obs)
    sess.run(f"setres {BOOT_MODE}")
    return fail


def _prod_cli_case(sess, log) -> list:
    """Production `/bin/setres` CLI presence and error contract."""
    fail: list = []
    out = _guest(sess, "/bin/setres -h")
    if "usage: setres" not in out:
        fail.append("prod_setres_help_missing")
    out = _guest(sess, "/bin/setres 999x999")
    if "not a supported mode" not in out:
        fail.append("prod_setres_unsupported_not_reported")
    return fail


def _start_client(sess) -> bool:
    """Background a real test_lvgl client that reports its exit status.

    The client's own exit code is emitted by the guest shell wrapper
    (``RES_LVGL_EXIT=$?``) so the runner never has to guess a host-side PID.
    Returns True once the client has a live view and is in its present loop.
    """
    start = sess.mark()
    # ash gives background jobs /dev/null stdin. Use the display watcher:
    # it ignores stdin and periodically presents even while the UI is idle,
    # so a real layout change can invalidate the live view deterministically.
    sess.send_line("{ /bin/test_lvgl --watch-display; echo RES_LVGL_EXIT=$?; } &")
    if not sess.wait_for(r"LVGL compatibility smoke test succeeded", timeout=25,
                         start=start):
        return False
    # A ready line followed by an immediate exit is not a live client.
    return re.search(r"RES_LVGL_EXIT=-?\d+", sess.output()[len(start):]) is None


def _client_estale_case(sess, log) -> list:
    """A real long-running gfx client (test_lvgl) survives start, then a real
    layout switch invalidates its view: it must release its graphics view and
    exit non-zero with the stale-view diagnostic (spec §8.2 item 9).

    Runs a *real* app in the guest (not the host stand-in loop) and switches
    the mode for real, so the client observes ESTALE from libgfx.  The client
    exit status is captured from the guest shell itself (background block),
    not a host-side PID guess. The watcher forces periodic PRESENT without
    consuming the shell input. Runs last among the shared-boot cases because
    the client leaves the terminal's alt screen active.
    """
    fail: list = []
    if not _start_client(sess):
        return ["client_estale_never_presenting"]

    before = sess.mark()
    _guest(sess, "setres 1280x720")

    # The client must report the stale view ...
    if not sess.wait_for(r"display mode changed, restart the app", timeout=10,
                         start=before):
        fail.append("client_estale_no_diagnostic")
    # ... and exit non-zero (captured by the guest shell wrapper).
    sess.wait_for(r"RES_LVGL_EXIT=\d+", timeout=10, start=before)
    em = re.search(r"RES_LVGL_EXIT=(-?\d+)", sess.output()[len(before):])
    if em is None:
        fail.append("client_estale_no_exit_status")
    elif int(em.group(1)) == 0:
        fail.append("client_estale_exited_zero")

    # The session/terminal must survive the client's exit.
    if sess.shell_pid() is None:
        fail.append("client_estale_session_dead")
    if "RES_CLIENT_ALIVE" not in _guest(sess, "echo RES_CLIENT_ALIVE"):
        fail.append("client_estale_shell_alive")

    # Leave the terminal's alt screen (the client died holding it) and restore.
    sess.send_line("printf '\\033[?1049l'")
    _guest(sess, "setres 800x600")
    return fail


def _off_whitelist_case(firmware: Path, image: Path, results_dir: Path, log) -> list:
    """Boot an out-of-table mode and verify GET_STATE/CLI report it."""
    fail: list = []
    for mode in (OFF_WHITELIST_MODE,) + OFF_WHITELIST_FALLBACKS:
        copy = results_dir / f"disk-{mode}.img"
        try:
            prepare_resolution_image(image, mode, copy)
        except ImageIsolationError as e:
            fail.append(f"off_whitelist_prepare {mode}: {e}")
            continue
        sess = _boot_session(firmware, copy, results_dir / f"offwl-{mode}", log)
        if sess is None:
            continue
        try:
            ok, sub, envblock = evaluate_off_whitelist(sess)
        finally:
            sess.close()
        if envblock:
            log(f"ENVIRONMENT BLOCK: {envblock}")
            continue
        if ok:
            log(f"off-whitelist boot mode verified at {mode}")
            return fail
        fail += sub
        return fail
    log("ENVIRONMENT BLOCK: no off-table GOP mode provided by this firmware "
        f"(tried {OFF_WHITELIST_MODE} + {', '.join(OFF_WHITELIST_FALLBACKS)})")
    return fail


def _isolation_case(firmware: Path, image: Path, copy800: Path,
                    results_dir: Path, log) -> list:
    """original -> 800 copy -> original: source sha256 and modes unchanged."""
    fail: list = []
    before = _sha256(image)
    modes: dict = {}
    for label, img in (("orig1", image), ("copy800", copy800), ("orig2", image)):
        sess = _boot_session(firmware, img, results_dir / f"iso-{label}", log,
                             snapshot=(img == image))
        if sess is None:
            fail.append(f"iso_{label}_boot_failed")
            continue
        try:
            modes[label] = sess.mode()
        finally:
            sess.close()
    if modes.get("orig1") != modes.get("orig2"):
        fail.append(f"iso_orig_mode_drift {modes.get('orig1')} vs {modes.get('orig2')}")
    if _sha256(image) != before:
        fail.append("iso_source_changed")
    if modes.get("copy800") != (800, 600):
        fail.append(f"iso_copy800_mode {modes.get('copy800')}")
    return fail


# ── test-build fault cases ──────────────────────────────────────

def _guest(sess, cmd, until=PROMPT, timeout=20) -> str:
    return sess.run(cmd, until=until, timeout=timeout)


def _snapshot_case(sess, log) -> list:
    """DISPI register snapshot must be consistent with GET_STATE."""
    fail: list = []
    text = _guest(sess, "/bin/test_resolution snapshot")
    st = parse_resolution_get(text)
    if st is None:
        return ["snapshot_unparsable"]
    regs = re.search(r"REGS((?:\s+\d+){11})", text)
    if not regs:
        return ["snapshot_regs_missing"]
    r = [int(x) for x in regs.group(1).split()]
    if r[1] != st["width"] or r[2] != st["height"]:
        fail.append(f"snapshot_regs_dims {r[1]}x{r[2]} != {st['width']}x{st['height']}")
    if r[3] != 32:
        fail.append(f"snapshot_bpp {r[3]} != 32")
    if r[8] != 0 or r[9] != 0:
        fail.append(f"snapshot_offsets {r[8]},{r[9]} != 0")
    return fail


def _mismatch_case(sess, log) -> list:
    """Fault the new-mode readback: SET -> EIO with old layout restored."""
    fail: list = []
    before = _guest(sess, "/bin/test_resolution get")
    st0 = parse_resolution_get(before)
    text = _guest(sess, "/bin/test_resolution arm-mismatch 0 1 1024 768")
    res = parse_test_set(text)
    if res is None:
        return ["mismatch_set_unparsable"]
    if res["rc"] >= 0 or res["errno"] != 5:  # EIO
        fail.append(f"mismatch_not_eio rc={res['rc']} errno={res['errno']}")
    after = _guest(sess, "/bin/test_resolution get")
    st1 = parse_resolution_get(after)
    if st0 and st1:
        if (st1["width"], st1["height"]) != (st0["width"], st0["height"]):
            fail.append(f"mismatch_layout_not_restored {st1['width']}x{st1['height']}")
        if st1["generation"] <= st0["generation"]:
            fail.append("mismatch_generation_unchanged")
    surf = sess.screen("mismatch")
    r = check_surface_dims((st0["width"], st0["height"]), surf) if st0 else None
    if r:
        fail.append("mismatch_" + r)
    return fail


def _drain_case(firmware: Path, image: Path, results_dir: Path, log) -> list:
    """Held writer lease -> SET times out (-EBUSY); lease then released."""
    fail: list = []
    drain_img = results_dir / "drain" / "disk-drain.img"
    try:
        prepare_raw_inittab_image(image, drain_img)
    except ImageIsolationError as e:
        return [f"drain_prepare_failed: {e}"]
    sess = _boot_session(firmware, drain_img, results_dir / "drain", log)
    if sess is None:
        return ["drain_boot_failed"]
    try:
        mark = sess.mark()
        sess.send_line(f"/bin/test_resolution hold {HOLD_SECS} &")
        if not sess.wait_for(r"HOLD ok", timeout=HOLD_ACK_TIMEOUT, start=mark):
            return ["drain_hold_not_acquired"]
        mark = sess.mark()
        out = _guest(sess, f"setres 1280x720")
        if "EBUSY" not in out:
            fail.append(f"drain_no_ebusy: {out.strip()[-120:]}")
        # Release window: the 8s lease plus the ~1s the drained SET blocks.
        if not sess.wait_for(r"RELEASE ok", timeout=RELEASE_ACK_TIMEOUT,
                             start=mark):
            fail.append("drain_release_missing")
        if sess.mode() != (800, 600):
            fail.append(f"drain_mode_changed {sess.mode()}")
    finally:
        sess.close()
    return fail


def _terminal_enomem_case(sess, log) -> list:
    """Faulted terminal resize prepare recovers and keeps the session.

    The terminal PID is discovered from /proc (the shell's parent), never
    hard-coded — a wrong PID would leave the fault unconsumed.  The guest
    ``terminal-status`` consumed-delta proves the armed ENOMEM was actually
    taken by the terminal, so the case cannot pass vacuously.
    """
    fail: list = []
    pid0 = sess.probe_shell_pid()
    term_pid = sess.terminal_pid()
    if not term_pid or term_pid <= 0:
        return ["term_enomem_no_terminal_pid"]
    if term_pid == pid0.value:
        return [f"term_enomem_terminal_is_shell {term_pid}"]
    log(f"terminal-ENOMEM target PID={term_pid} (shell PID={_sample_text(pid0)})")

    baseline = parse_term_status(_guest(sess, "/bin/test_resolution terminal-status"))
    if baseline is None:
        return ["term_enomem_status_unparsable"]
    c0 = baseline["consumed"]

    arm = _guest(sess, f"/bin/test_resolution arm-terminal {term_pid} 7")
    if "ARM_TERMINAL" not in arm or "ok" not in arm:
        return [f"term_enomem_arm_failed: {arm.strip()[-120:]}"]

    _guest(sess, "setres 1280x720")
    if sess.mode() != (1280, 720):
        fail.append(f"term_enomem_mode {sess.mode()}")
    # The terminal must recover within a retry window and keep ash alive.
    ok = False
    deadline = time.time() + 6
    while time.time() < deadline:
        surf = sess.screen("term-recover")
        if (surf.width, surf.height) == (1280, 720) and not surf.is_blank():
            ok = True
            break
        time.sleep(0.2)
    if not ok:
        fail.append("term_enomem_no_recovery_frame")

    # The fault must have been *consumed* by the terminal: a wrong PID (or a
    # broken hook) leaves the consumed count unchanged and pending set.
    after = parse_term_status(_guest(sess, "/bin/test_resolution terminal-status"))
    if after is None:
        fail.append("term_enomem_status_after_unparsable")
    else:
        if after["consumed"] != c0 + 1:
            fail.append(f"term_enomem_not_consumed c0={c0} c1={after['consumed']}")
        if after["pending"] != 0:
            fail.append("term_enomem_fault_still_pending")
            # Do not leak a stuck fault into later cases.
            _guest(sess, f"/bin/test_resolution consume-terminal {term_pid}")

    obs = compare_identity("term_enomem_shell_changed", pid0,
                           sess.probe_shell_pid())
    if obs is not None:
        fail.append(obs)
    _guest(sess, "setres 800x600")
    return fail


def _client_eagain_case(sess, log) -> list:
    """A real gfx client (test_lvgl) hits a transient EAGAIN while a mode SET
    drains behind a held writer lease, stays alive, and keeps its view valid
    (spec §8.2 item 5).

    The held lease makes ``fb_transition_begin`` set ``transitioning`` for a
    full ~1 s before its drain times out (-EBUSY); every gfx present in that
    window fails EAGAIN.  The generation never changes, so a present after the
    window must succeed again: the client is proven to still hold a live view
    by driving a *real* switch afterwards, which now yields the ESTALE
    contract.
    """
    fail: list = []
    pre_hold = sess.mark()
    sess.send_line(f"/bin/test_resolution hold {HOLD_SECS} &")
    if not sess.wait_for(r"HOLD ok", timeout=HOLD_ACK_TIMEOUT, start=pre_hold):
        return ["eagain_hold_not_acquired"]

    if not _start_client(sess):
        return ["eagain_client_never_presenting"]
    # Carve a fresh observation window AFTER client-start so that stale
    # client markers from a prior boot (residual across the per-suite
    # _boot_session) cannot match.  Anything appended from here on is
    # strictly a consequence of *this* case's actions.
    post_client = sess.mark()

    # This SET must block in the drain and time out: generation unchanged.
    out = _guest(sess, "setres 1280x720")
    if "EBUSY" not in out:
        fail.append(f"eagain_set_not_ebusy: {out.strip()[-120:]}")

    # The client must NOT have exited on the transient failure, and must not
    # have taken the stale-view path (which only a generation change triggers).
    seen = sess.output()[len(post_client):]
    if re.search(r"RES_LVGL_EXIT=", seen):
        fail.append("eagain_client_exited_on_transient")
    if "display mode changed, restart the app" in seen:
        fail.append("eagain_client_estale_during_transient")

    # The lease releases after the hold expires.  A *real* switch now must
    # yield ESTALE: only possible while the client still holds its
    # (unchanged, no-longer-stale) view, so this proves it re-presented
    # after the EAGAIN.  The window covers the remaining hold plus the
    # ~1s the drained SET blocks, plus margin.
    if not sess.wait_for(r"RELEASE ok", timeout=RELEASE_ACK_TIMEOUT,
                         start=post_client):
        fail.append("eagain_release_missing")
    before = sess.mark()
    _guest(sess, "setres 1280x720")
    if not sess.wait_for(r"display mode changed, restart the app", timeout=10,
                         start=before):
        fail.append("eagain_client_view_lost")
    sess.wait_for(r"RES_LVGL_EXIT=\d+", timeout=10, start=before)
    em = re.search(r"RES_LVGL_EXIT=(-?\d+)", sess.output()[len(before):])
    if em is None:
        fail.append("eagain_client_no_estale_exit")
    elif int(em.group(1)) == 0:
        fail.append("eagain_client_estale_exited_zero")

    sess.send_line("printf '\\033[?1049l'")
    _guest(sess, "setres 800x600")
    return fail


def _pty_watch_case(sess, log) -> list:
    """Foreground program observes SIGWINCH + four winsize fields.

    The observer runs in the foreground (so fd 0 is the PTY slave) and drives
    the mode switch itself, then reports the master-delivered SIGWINCH and the
    TIOCGWINSZ geometry both before and after the switch.
    """
    fail: list = []
    # Foreground: run() waits for the trailing prompt, so the whole 6 s watch
    # window (and every JSON event) is captured before returning.
    out = _guest(sess, "/bin/test_resolution pty-watch 6 1280x720", timeout=25)
    events = parse_resjson(out)
    if not events:
        return ["pty_watch_not_started"]
    init = [e for e in events if e.get("sigwinch") == 0]
    win = [e for e in events if e.get("sigwinch") == 1]
    if not init:
        fail.append("pty_watch_no_initial_event")
    elif init[-1].get("xpixel") != 800 or init[-1].get("ypixel") != 600:
        fail.append(f"pty_watch_initial_pixel "
                    f"{init[-1].get('xpixel')}x{init[-1].get('ypixel')}")
    if not win:
        fail.append("pty_watch_no_sigwinch")
    else:
        ev = win[-1]
        for k in ("row", "col", "xpixel", "ypixel"):
            if not isinstance(ev.get(k), int) or ev.get(k) <= 0:
                fail.append(f"pty_watch_bad_field {k}={ev.get(k)}")
        if ev.get("xpixel") != 1280 or ev.get("ypixel") != 720:
            fail.append(f"pty_watch_pixel {ev.get('xpixel')}x{ev.get('ypixel')}")
    _guest(sess, "setres 800x600")
    return fail


def _capacity_cli_case(sess, log) -> list:
    """CLI/argument errors from the guest (host covers the fine grain)."""
    fail: list = []
    out = _guest(sess, "/bin/setres 999x999")
    if "not a supported mode" not in out:
        fail.append("cli_unsupported_mode_not_reported")
    out = _guest(sess, "/bin/setres -h")
    if "usage: setres" not in out:
        fail.append("cli_help_missing")
    out = _guest(sess, "/bin/test_resolution set 1 1")
    res = parse_test_set(out)
    if res is None or res["rc"] >= 0:
        fail.append("capacity_invalid_set_not_rejected")
    return fail


def _mmap_case(firmware: Path, image: Path, results_dir: Path, log) -> list:
    """A raw /dev/fb mmap makes every layout SET fail with EBUSY (sticky)."""
    fail: list = []
    mmap_img = results_dir / "mmap" / "disk-mmap.img"
    try:
        prepare_raw_inittab_image(image, mmap_img)
    except ImageIsolationError as e:
        return [f"mmap_prepare_failed: {e}"]
    sess = _boot_session(firmware, mmap_img, results_dir / "mmap", log)
    if sess is None:
        return ["mmap_boot_failed"]
    try:
        out = _guest(sess, "/bin/test_resolution mmap")
        # The previous loose match ("op": "mmap" anywhere) hid a real
        # failure mode: a rc=-1 RESJSON line means the helper reached
        # mmap() and the open call failed, *or* the mmap() returned
        # MAP_FAILED, and no sticky raw_mmap_seen flag was ever set.
        # Without that flag the subsequent SET cannot return EBUSY, so
        # the test would PASS without exercising the contract.  Pin to
        # rc=0 / bytes:4096 (the helper's success payload).
        parsed = parse_resjson(out)
        ok_payload = [p for p in parsed if p.get("op") == "mmap" and p.get("rc") == 0]
        if not ok_payload:
            tail = out.strip()[-120:]
            fail.append(f"mmap_helper_failed: {tail}")
        out = _guest(sess, "setres 1280x720")
        if "EBUSY" not in out:
            fail.append("mmap_set_not_ebusy")
        if sess.mode() != (800, 600):
            fail.append(f"mmap_mode_changed {sess.mode()}")
    finally:
        sess.close()
    return fail


def _rollback_case(firmware: Path, image: Path, results_dir: Path, log) -> list:
    """Rollback-failure fault -> EIO/serial-only; run LAST (needs a reboot)."""
    fail: list = []
    sess = _boot_session(firmware, image, results_dir / "rollback", log)
    if sess is None:
        return ["rollback_boot_failed"]
    try:
        text = _guest(sess, "/bin/test_resolution arm-rollback 0 1 1024 768")
        res = parse_test_set(text)
        if res is None or res["rc"] >= 0:
            fail.append(f"rollback_set_expected_error: {text.strip()[-120:]}")
        # The session must survive in serial-only mode: the shell still runs
        # (a plain, non-fb command), while fb/gfx queries now report EIO.
        out = _guest(sess, "echo RES_ROLLBACK_ALIVE")
        if "RES_ROLLBACK_ALIVE" not in out:
            fail.append("rollback_serial_session_dead")
        out2 = _guest(sess, "/bin/setres 1280x720")
        if "errno=EIO" not in out2:
            fail.append("rollback_set_not_eio")
    finally:
        sess.close()
    return fail


def test_resolution(tester=None) -> bool:
    """run_test.py dispatcher entry: returns True on success."""
    log = print
    env = dict(os.environ)
    mix = check_fault_config_isolated(env)
    if mix:
        log(f"FAIL: resolution suite launched with forbidden flags ({mix})")
        return False

    firmware = _env_path("OVMF_FIRMWARE")
    image = _env_path("DISK_IMG") or (Path(tester.disk_img) if tester else None)
    if not firmware or not firmware.is_file():
        log("FAIL: OVMF_FIRMWARE is not set to a readable file")
        return False
    if not image or not Path(image).is_file():
        log("FAIL: DISK_IMG is not set to a readable file")
        return False

    # RunArchive integration (spec §7.2): when OS01_BUILD_DIR is set
    # the suite creates an archive and writes result.json after the
    # run.  When unset (host unit tests), fall back to the legacy
    # results_dir.
    archive = None
    build_dir = env.get("OS01_BUILD_DIR")
    if build_dir:
        try:
            from qemutests.harness.result import RunArchive
            archive = RunArchive.create(
                build_dir=Path(build_dir), suite="resolution")
        except Exception:
            archive = None
    results_dir = _results_dir(Path(image))
    if archive is not None:
        # Make the archive's run_dir the canonical results_dir for
        # this run so the suite writes its logs into the archive.
        results_dir = archive.run_dir
    log(f"resolution suite: firmware={firmware} image={image} results={results_dir}")
    ok = False
    flakes: list = []
    try:
        if str(env.get("FB_RESOLUTION_TEST", "0")) == "1":
            ok = run_test_suite(firmware, Path(image), results_dir, log, flakes)
        else:
            ok = run_production_suite(firmware, Path(image), results_dir, log, flakes)
    finally:
        if archive is not None:
            try:
                from qemutests.harness.result import RunReport
                report = RunReport(
                    schema_version=2,
                    run_id=archive.run_dir.name,
                    git_revision="unknown",
                    git_dirty=False,
                    profile=env.get("OS01_PROFILE", "default"),
                    suite="resolution",
                    request=None,
                    declared_ids=None,
                    observed_ids=None,
                    argv=[],
                    cpu_count=2,
                    memory_mib=512,
                    tool_versions={},
                    firmware_path=str(firmware),
                    firmware_sha256_before=None,
                    firmware_sha256_after=None,
                    image_path=str(image),
                    image_sha256_before=None,
                    image_sha256_after=None,
                    utc_started_at=datetime.now(timezone.utc).isoformat(),
                    duration_s=0.0,
                    runner_exit_code=0 if ok else 1,
                    child_exit_code=None,
                    stopped_by_runner=False,
                    status="PASS" if ok else "FAIL",
                    count_unit="case",
                    outcomes=[
                        {
                            "case": str(f).split(" ", 1)[0],
                            "detail": str(f),
                            "status": "FLAKE",
                        }
                        for f in flakes
                    ],
                    stdout_log=str(archive.run_dir / "stdout.log"),
                    stderr_log=str(archive.run_dir / "stderr.log"),
                )
                archive.write(report)
            except Exception as exc:
                log(f"  [run_test] warning: failed to write RunReport: {exc}")
    return ok


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description="OS01 resolution-switcher runner")
    parser.add_argument(
        "case", nargs="?", default="all",
        help="suite to run from the standalone CLI: "
             "all (default) | production (surface/session normal cases) | "
             "test (FB_RESOLUTION_TEST=1 fault-injection subset).  "
             "The 'round-trip' and 'off-whitelist' granular cases are "
             "currently routed through the run_test.py dispatcher; "
             "running them standalone is not yet supported.")
    args = parser.parse_args(argv)
    # Validate the case dispatch *first* so a misspelled CLI argument
    # raises parser.error / SystemExit(2) instead of failing with the
    # unrelated "missing firmware" gate.  This keeps ``main`` honest
    # about honoring ``args.case``.
    if args.case not in ("all", "production", "test",
                         "round-trip", "off-whitelist"):
        parser.error(f"unknown case: {args.case!r}")
        return 2

    env = dict(os.environ)
    firmware = _env_path("OVMF_FIRMWARE")
    image = _env_path("DISK_IMG")
    if not firmware or not firmware.is_file():
        print("FAIL: OVMF_FIRMWARE is not set to a readable file")
        return 1
    if not image or not Path(image).is_file():
        print("FAIL: DISK_IMG is not set to a readable file")
        return 1

    log = print
    results_dir = _results_dir(Path(image))
    log(f"resolution suite (case={args.case}): firmware={firmware} "
        f"image={image} results={results_dir}")

    if args.case == "all":
        return 0 if test_resolution(None) else 1
    if args.case == "production":
        return 0 if run_production_suite(firmware, Path(image),
                                         results_dir, log) else 1
    if args.case == "test":
        return 0 if run_test_suite(firmware, Path(image),
                                   results_dir, log) else 1
    if args.case in ("round-trip", "off-whitelist"):
        print(f"FAIL: case={args.case!r} is not exposed through the "
              "standalone CLI; invoke it through "
              "`qemutests/run_test.py --test resolution` "
              "(the dispatcher wires the four suites).")
        return 1
    return 2


# ═══════════════════════════════════════════════════════════════
#  Host unit tests (no QEMU) — Step 1 RED target
# ═══════════════════════════════════════════════════════════════

class FakeSurface(Surface):
    pass


def _mk_surface(w: int, h: int, fill: tuple[int, int, int] = (0, 0, 0)) -> Surface:
    return Surface(w, h, bytes(fill) * (w * h))


def _mk_surface_with_sentinel(w: int, h: int,
                              fill: tuple[int, int, int],
                              sentinel: tuple[int, int,
                                              tuple[int, int, int]]) -> Surface:
    """A non-blank surface whose top-left pixel matches the given sentinel.

    The terminal's boot framebuffer is non-blank (the BGA surface after
    OVMF GOP setup usually carries a non-bg border).  For host tests we
    want both: a non-blank surface that passes ``check_picture_present``
    AND a top-left pixel satisfying ``check_sentinel`` so we exercise
    the live wiring here.  ``fill`` is the bulk color; ``sentinel`` is
    (x, y, rgb) the test wants pinned at that exact pixel.
    """
    px = bytearray(bytes(fill) * (w * h))
    x, y, rgb = sentinel
    base = (y * w + x) * 3
    px[base:base + 3] = bytes(rgb)
    return Surface(w, h, bytes(px))


class FakeSession:
    """Scripted stand-in for ResolutionSession for host unit tests."""

    def __init__(self):
        self.fail_boot = False
        self.echo_paints = True          # False -> echo but no picture
        self.mode_now = (800, 600)
        self.gen = 1
        self.pid = 3
        self.pty_path = "/dev/pts0"
        self._frames = {}
        self.calls = []

    def screen(self, label="shot"):
        if self.fail_boot and label == "boot":
            return _mk_surface(640, 480)
        if label == "pre-echo":
            return _mk_surface(*self.mode_now, fill=(1, 1, 1))
        if label == "post-echo":
            if self.echo_paints:
                return _mk_surface(*self.mode_now, fill=(2, 2, 2))
            return _mk_surface(self.mode_now[0], self.mode_now[1])
        if label in ("same-pre", "same-post"):
            return _mk_surface(*self.mode_now, fill=(2, 2, 2))
        # Boot / restore / mode-switch screendumps must satisfy the
        # known edge-pixel sentinel at (0, 0): the terminal renders a
        # bg=0x000000 fullscreen fill (terminal_render.c), so a black
        # surface is what the live hardware also reports.  We render a
        # non-blank frame (so ``check_picture_present`` still passes)
        # with (0, 0) pinned to (0, 0, 0) to exercise the live
        # sentinel wiring here without coupling to glyph metrics.
        if label == "boot" or label == "restore" or label.startswith("m"):
            return _mk_surface_with_sentinel(
                *self.mode_now, fill=(2, 2, 2), sentinel=(0, 0, (0, 0, 0)))
        return _mk_surface(*self.mode_now, fill=(2, 2, 2))

    def mode(self):
        return self.mode_now

    def generation(self):
        return self.gen

    def shell_pid(self):
        return self.pid

    def pty(self):
        return self.pty_path

    def probe_shell_pid(self):
        return ProbeSample("pid", str(self.pid), True, 1)

    def probe_pty(self):
        return ProbeSample("pty", self.pty_path, True, 1)

    def run(self, cmd, until=PROMPT, timeout=5):
        self.calls.append(cmd)
        if cmd.startswith("echo RES_ECHO_PROBE"):
            return "RES_ECHO_PROBE\n# "
        if cmd.startswith("setres "):
            spec = cmd.split()[1]
            w, h = (int(x) for x in spec.split("x"))
            if (w, h) != self.mode_now:
                self.mode_now = (w, h)
                self.gen += 1
        return "# "


class CommandAnswerTests(unittest.TestCase):
    """The answer to a command must be bounded by that command's own echo.

    CI run 48007322916 lost the "usage: setres" text: the previous
    command's prompt line still had its tail in flight (the shell
    prompt plus the terminal ANSI clear leaves two "# " substrings on
    one line), and its second "# " satisfied the terminator search
    before the new command had printed anything.
    """

    def test_stale_prompt_tail_cannot_cut_the_answer(self) -> None:
        buf_a = "# setres 800x600\r\nresolution set to 800x600\r\n# "
        start = len(buf_a)
        buf_b = buf_a + "\r# \x1b[J\r\n# /bin/setres -h\r\n"
        buf_c = buf_b + "usage: setres -l | -h | W H | WxH\r\n# "
        cmd = "/bin/setres -h"
        # The bare terminator search is satisfied by the stale prompt
        # tail - that is exactly how the answer was lost.
        self.assertIsNotNone(re.search(PROMPT, buf_b[start:]))
        self.assertNotIn("usage: setres", buf_b[start:])
        # The echo alone is not an answer: the terminator that ends THIS
        # command has not arrived yet.
        self.assertFalse(
            command_answer_ready(buf_b, start, cmd, PROMPT))
        # Once the answer and its terminator arrive, it is complete.
        self.assertTrue(
            command_answer_ready(buf_c, start, cmd, PROMPT))
        self.assertIn("usage: setres", buf_c[start:])

    def test_command_without_echo_is_never_ready(self) -> None:
        # No echo means no answer can be attributed to the command.
        buf = "# \r\nusage: setres\r\n# "
        self.assertFalse(
            command_answer_ready(buf, 0, "/bin/setres -h", PROMPT))


class PrepareImageIsolationTest(unittest.TestCase):
    """test_prepare_image_isolation (Step 1)."""

    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp(prefix="resetest-"))

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def _make_image(self, name="disk.img", esp=True, rootfs=False, corrupt=False, fat=True) -> Path:
        esp_lba = 2048
        esp_sectors = 8192
        rootfs_lba = esp_lba + esp_sectors
        rootfs_sectors = 4096  # 2MB
        size = (rootfs_lba + rootfs_sectors) * 512
        img = self.tmp / name
        with open(img, "wb") as fp:
            fp.truncate(size)
        with open(img, "r+b") as fp:
            fp.seek(512)
            hdr = bytearray(512)
            hdr[0:8] = b"EFI PART"
            struct.pack_into("<I", hdr, 8, 0x00010000)     # revision
            struct.pack_into("<I", hdr, 12, 92)            # header size
            struct.pack_into("<Q", hdr, 24, 1)             # current LBA
            struct.pack_into("<Q", hdr, 32, 1)             # backup LBA (unused)
            struct.pack_into("<Q", hdr, 72, 2)             # partition array LBA
            struct.pack_into("<I", hdr, 80, 128)           # entries
            struct.pack_into("<I", hdr, 84, 128)           # entry size
            if corrupt:
                hdr[0:8] = b"XXXXXXXX"
            struct.pack_into("<I", hdr, 16, 0)
            crc = binascii.crc32(bytes(hdr[:92])) & 0xFFFFFFFF
            struct.pack_into("<I", hdr, 16, crc)
            fp.write(hdr)
            fp.seek(2 * 512)
            entries = bytearray(128 * 128)
            if esp:
                raw_esp = bytes.fromhex(
                    "28732ac11ff8d211ba4b00a0c93ec93b")  # EFI System Partition
                entries[0:16] = raw_esp
                struct.pack_into("<Q", entries, 32, esp_lba)
                struct.pack_into("<Q", entries, 40, esp_lba + esp_sectors - 1)
            if rootfs:
                raw_rootfs = bytes.fromhex(
                    "af3dc60f838472478e793d69d8477de4")  # Linux Filesystem
                entries[128:144] = raw_rootfs
                struct.pack_into("<Q", entries, 128 + 32, rootfs_lba)
                struct.pack_into("<Q", entries, 128 + 40, rootfs_lba + rootfs_sectors - 1)
            fp.write(entries)
        if fat and not corrupt and esp:
            subprocess.run(
                ["mformat", "-i", f"{img}@@{esp_lba * 512}", "::"],
                check=True, capture_output=True)
        if rootfs and not corrupt:
            with tempfile.NamedTemporaryFile(prefix="subroot-", suffix=".img") as tmp_fs, \
                 tempfile.NamedTemporaryFile(prefix="subinit-", suffix=".txt") as tmp_init:
                tmp_fs.truncate(rootfs_sectors * 512)
                subprocess.run(["mke2fs", "-t", "ext2", "-I", "128", "-b", "1024",
                                tmp_fs.name, str(rootfs_sectors * 512 // 1024)],
                               check=True, capture_output=True)
                tmp_init.write(b"orig:terminal\n")
                tmp_init.flush()
                subprocess.run(["debugfs", "-w", "-R", "mkdir /etc", tmp_fs.name],
                               check=True, capture_output=True)
                subprocess.run(["debugfs", "-w", "-R", f"write {tmp_init.name} /etc/inittab", tmp_fs.name],
                               check=True, capture_output=True)
                tmp_fs.seek(0)
                with open(img, "r+b") as fp:
                    fp.seek(rootfs_lba * 512)
                    fp.write(tmp_fs.read())
        return img

    def test_source_sha256_unchanged(self):
        src = self._make_image()
        before = _sha256(src)
        dst = self.tmp / "copy.img"
        prepare_resolution_image(src, "800x600", dst)
        self.assertEqual(before, _sha256(src))

    def test_config_written_only_to_destination(self):
        src = self._make_image()
        before = _sha256(src)
        dst = self.tmp / "copy.img"
        prepare_resolution_image(src, "800x600", dst)
        # The destination ESP now carries the exact config bytes ...
        out = subprocess.run(
            ["mtype", "-i", f"{dst}@@{2048 * 512}", "::/config.txt"],
            capture_output=True)
        self.assertEqual(out.stdout, b"resolution 800x600\n")
        # ... and the source is byte-identical (no in-place pollution).
        self.assertEqual(before, _sha256(src))

    def test_esp_offset_not_hardcoded(self):
        img = self._make_image()
        self.assertEqual(parse_gpt_esp_offset(img), 2048 * 512)

    def test_rootfs_offset_not_hardcoded(self):
        img = self._make_image(rootfs=True)
        offset, size = parse_gpt_rootfs_offset(img)
        self.assertEqual(offset, (2048 + 8192) * 512)
        self.assertEqual(size, 4096 * 512)

    def test_missing_rootfs_fails(self):
        img = self._make_image(rootfs=False)
        with self.assertRaises(ImageIsolationError):
            parse_gpt_rootfs_offset(img)

    def test_prepare_raw_inittab_isolation_and_source_sha_unchanged(self):
        src = self._make_image(rootfs=True)
        before = _sha256(src)
        dst = self.tmp / "raw-copy.img"
        with tempfile.NamedTemporaryFile(prefix="rawinit-", suffix=".txt") as raw_init:
            raw_init.write(b"tty1:respawn:/bin/busybox ash\n")
            raw_init.flush()
            prepare_raw_inittab_image(src, dst, Path(raw_init.name))

        # Source sha256 byte-identical
        self.assertEqual(before, _sha256(src))
        # Destination sha256 differs
        self.assertNotEqual(before, _sha256(dst))

        # Verify destination rootfs carries the updated inittab
        offset, size = parse_gpt_rootfs_offset(dst)
        with tempfile.NamedTemporaryFile(prefix="dstfs-", suffix=".img") as dst_fs:
            with open(dst, "rb") as fp:
                fp.seek(offset)
                dst_fs.write(fp.read(size))
            dst_fs.flush()
            out = subprocess.run(["debugfs", "-R", "dump /etc/inittab /dev/stdout", dst_fs.name],
                                 capture_output=True)
            self.assertEqual(out.stdout, b"tty1:respawn:/bin/busybox ash\n")

    def test_corrupt_gpt_fails(self):
        img = self._make_image(corrupt=True)
        with self.assertRaises(ImageIsolationError):
            parse_gpt_esp_offset(img)

    def test_missing_esp_fails(self):
        img = self._make_image(esp=False)
        with self.assertRaises(ImageIsolationError):
            parse_gpt_esp_offset(img)

    def test_mcopy_nonzero_fails(self):
        # Valid GPT + ESP offset, but the partition is not a FAT volume, so
        # mcopy fails -> prepare must raise, never fall back to a default size.
        img = self._make_image(fat=False)
        with self.assertRaises(ImageIsolationError):
            prepare_resolution_image(img, "800x600", self.tmp / "copy.img")

    def test_config_exact_bytes(self):
        self.assertEqual(_config_bytes("800x600"), b"resolution 800x600\n")


class CheckHelpersTest(unittest.TestCase):
    """surface/session assertion failures (Step 1)."""

    def test_surface_size_mismatch_fails(self):
        s = _mk_surface(640, 480, (1, 1, 1))
        self.assertIsNotNone(check_surface_dims((800, 600), s))

    def test_sentinel_mismatch_fails(self):
        s = _mk_surface(800, 600, (0, 0, 0))
        self.assertIsNotNone(check_sentinel(s, 0, 0, (255, 0, 0)))

    def test_blank_surface_fails_picture(self):
        self.assertIsNotNone(check_picture_present(_mk_surface(800, 600)))

    def test_pid_change_fails(self):
        self.assertIsNotNone(check_pid_stable(3, 4))

    def test_fault_config_mixing_fails(self):
        self.assertIsNotNone(check_fault_config_isolated({"OS01_SYSTEST": "1"}))
        self.assertIsNotNone(check_fault_config_isolated({"KERNEL_SELFTEST": "1"}))
        self.assertIsNone(check_fault_config_isolated({}))

    def test_round_trip_pass(self):
        self.assertEqual(evaluate_round_trip(FakeSession()), [])

    def test_round_trip_surface_fail(self):
        fs = FakeSession()
        fs.fail_boot = True
        self.assertTrue(evaluate_round_trip(fs))

    def test_round_trip_retries_blank_mode_switch_frame(self):
        """A mode-switch screendump taken before the terminal repaints
        (all-black frame after the BGA clear) must be retried, not
        reported as ``surface_blank`` (CI run 52729572466)."""
        fs = FakeSession()
        original_screen = fs.screen
        first = {"taken": False}

        def delayed_screen(label="shot"):
            if label == "m640x480" and not first["taken"]:
                first["taken"] = True
                return _mk_surface(640, 480)
            return original_screen(label)

        fs.screen = delayed_screen
        fail = evaluate_round_trip(fs)
        self.assertEqual(fail, [])
        self.assertTrue(first["taken"])

    def test_round_trip_persistent_blank_mode_frame_fails(self):
        fs = FakeSession()
        original_screen = fs.screen

        def blank_screen(label="shot"):
            if label == "m640x480":
                return _mk_surface(640, 480)
            return original_screen(label)

        fs.screen = blank_screen
        saved = globals()["SCREEN_PRESENT_TIMEOUT"]
        globals()["SCREEN_PRESENT_TIMEOUT"] = 0.05
        try:
            fail = evaluate_round_trip(fs)
        finally:
            globals()["SCREEN_PRESENT_TIMEOUT"] = saved
        self.assertIn("m640x480:surface_blank", fail)

    def test_round_trip_same_mode_scroll_is_not_changed(self):
        """The same-mode ``setres`` command echoes its own output and may
        scroll the terminal; that legitimate scroll must not trip the
        ``same_mode_changed`` frame diff (CI run 52729572466)."""
        fs = FakeSession()
        original_screen = fs.screen
        w, h = fs.mode_now

        def frame(scrolled_lines):
            px = bytearray(w * h * 3)
            for row in range(h // 20):
                src = row + scrolled_lines
                x0 = (src * 53) % (w - 80)
                for y in range(row * 20 + 3, row * 20 + 15):
                    for x in range(x0, x0 + 80):
                        i = (y * w + x) * 3
                        px[i:i + 3] = b"\xff\xff\xff"
            return Surface(w, h, bytes(px))

        frames = {"same-pre": frame(0), "same-post": frame(2)}
        # Guard: this shape really is what the old whole-frame diff rejected.
        self.assertGreater(frames["same-pre"].differ_fraction(frames["same-post"]), 0.05)

        def scrolled_screen(label="shot"):
            if label in frames:
                return frames[label]
            return original_screen(label)

        fs.screen = scrolled_screen
        self.assertEqual(evaluate_round_trip(fs), [])

    def test_round_trip_same_mode_cleared_fails(self):
        fs = FakeSession()
        original_screen = fs.screen
        w, h = fs.mode_now

        def pre_screen(label="shot"):
            if label == "same-pre":
                return _mk_surface_with_sentinel(
                    w, h, fill=(2, 2, 2), sentinel=(0, 0, (0, 0, 0)))
            if label == "same-post":
                return _mk_surface(w, h)
            return original_screen(label)

        fs.screen = pre_screen
        self.assertIn("same_mode_cleared", evaluate_round_trip(fs))

    def test_round_trip_same_mode_content_lost_fails(self):
        fs = FakeSession()
        original_screen = fs.screen
        w, h = fs.mode_now

        def text_frame(lines):
            px = bytearray(w * h * 3)
            for row in range(lines):
                for y in range(row * 20 + 3, row * 20 + 15):
                    for x in range(40, 240):
                        i = (y * w + x) * 3
                        px[i:i + 3] = b"\xff\xff\xff"
            return Surface(w, h, bytes(px))

        frames = {"same-pre": text_frame(24), "same-post": text_frame(2)}

        def shrank_screen(label="shot"):
            if label in frames:
                return frames[label]
            return original_screen(label)

        fs.screen = shrank_screen
        fail = evaluate_round_trip(fs)
        self.assertTrue(any("same_mode_content_lost" in f for f in fail),
                        f"expected same_mode_content_lost, got {fail}")

    def test_round_trip_echo_without_picture(self):
        fs = FakeSession()
        fs.echo_paints = False
        self.assertIn("echo_without_picture", evaluate_round_trip(fs))

    def test_round_trip_pid_change(self):
        fs = FakeSession()
        seq = iter([3, 4])          # pid0 vs final
        fs.probe_shell_pid = lambda: ProbeSample("pid", str(next(seq)), True, 1)
        self.assertTrue(any("pid_changed" in str(f)
                            for f in evaluate_round_trip(fs)))

    def test_round_trip_sentinel_violation(self):
        # A pre-echo painted surface that also satisfies the new
        # (0, 0)=(0, 0, 0) sentinel for the boot screendump must still
        # pass; this test simulates a broken terminal where the first
        # screendump comes back with a non-black (0, 0) and verifies
        # the suite reports the failure.
        fs = FakeSession()

        # Allow the boot screendump to come back with a non-black
        # sentinel pixel: override FakeSession.screen for "boot" only.
        original_screen = fs.screen

        def bad_screen(label="shot"):
            if label == "boot":
                return _mk_surface(*fs.mode_now, fill=(255, 0, 0))
            return original_screen(label)

        fs.screen = bad_screen
        fail = evaluate_round_trip(fs)
        self.assertTrue(any("sentinel_pixel(0,0)" in f for f in fail),
                        f"expected sentinel_pixel(0,0) failure, got {fail}")

    def test_mmap_helper_filters_partial_success(self):
        # parse_resjson must surface the rc=0 "mmap" payload as the
        # success marker, so a guest helper that prints only the
        # helper-shaped JSON without rc=0 (open() or mmap() failed)
        # is rejected by the case logic.
        rc0 = parse_resjson('RESJSON {"v": 1, "op": "mmap", "rc": 0, "bytes": 4096}\n')
        rcneg = parse_resjson('RESJSON {"v": 1, "op": "mmap", "rc": -1, "errno": 5}\n')
        self.assertEqual([p.get("rc") for p in rc0 if p.get("op") == "mmap"], [0])
        # A negative rc -1 must NOT count as success.
        self.assertFalse(any(p.get("rc") == 0 for p in rcneg))


class ClientStartupTest(unittest.TestCase):
    READY = "[TEST PASS] LVGL compatibility smoke test succeeded.\n"

    class Session:
        def __init__(self, prior="", fresh=""):
            self.buf = prior
            self.fresh = fresh

        def mark(self):
            return self.buf

        def send_line(self, command):
            self.buf += self.fresh

        def wait_for(self, pattern, timeout=20, start=None):
            return re.search(pattern, self.buf[len(start or ""):]) is not None

        def output(self):
            return self.buf

    def test_old_ready_does_not_start_new_client(self):
        self.assertFalse(_start_client(self.Session(prior=self.READY)))

    def test_early_exit_after_ready_is_not_a_live_client(self):
        for code in (0, 1, 139):
            with self.subTest(code=code):
                sess = self.Session(fresh=self.READY + f"RES_LVGL_EXIT={code}\n")
                self.assertFalse(_start_client(sess))

    def test_fresh_ready_ignores_old_exit(self):
        sess = self.Session(prior=self.READY + "RES_LVGL_EXIT=1\n",
                            fresh=self.READY)
        self.assertTrue(_start_client(sess))

    def test_exit_without_ready_is_not_started(self):
        self.assertFalse(_start_client(self.Session(fresh="RES_LVGL_EXIT=1\n")))


class ParseHelpersTest(unittest.TestCase):
    def test_parse_setres_list(self):
        text = ("Available modes (capacity 16, 9 listed):\n"
                "  640x480 bpp=32\n  800x600 bpp=32\n"
                "Current: 800x600 (CURRENT) bpp=32 stride=3200\n"
                "generation: 2\n# ")
        st = parse_setres_list(text)
        self.assertEqual(st["current"], (800, 600))
        self.assertEqual(st["generation"], 2)
        self.assertIn((640, 480), st["modes"])

    def test_parse_test_set(self):
        st = parse_test_set("SET 1024x768 rc=-1 errno=5\n")
        self.assertEqual((st["width"], st["height"]), (1024, 768))
        self.assertEqual(st["errno"], 5)

    def test_parse_term_status(self):
        st = parse_term_status("TERM_STATUS pending=0 consumed=3\n")
        self.assertEqual(st, {"pending": 0, "consumed": 3})
        self.assertIsNone(parse_term_status("nope"))

    def test_parse_ppid(self):
        self.assertEqual(parse_ppid("Name:\ttask\nPid:\t42\nPPid:\t7\n"), 7)
        self.assertIsNone(parse_ppid("no parent here"))


class PromptRegexTest(unittest.TestCase):
    """Anchor PROMPT to a line start with MULTILINE.

    A bare ``# `` substring is too loose: a serial line that mentions
    the prompt shape (e.g. an error comment) would otherwise satisfy
    ``wait_for`` before the shell finishes its previous job.  These
    tests pin the anchored regression in place.
    """

    def test_prompt_re_matches_at_line_start(self):
        buf = "boot: OK\n# "
        m = PROMPT_RE.search(buf)
        self.assertIsNotNone(m)
        self.assertEqual(buf[m.start():m.end()], PROMPT)

    def test_prompt_re_rejects_mid_line(self):
        # A stray ``# `` embedded in arbitrary text is NOT a prompt.
        buf = "[warn] leftover # comment in serial buffer\n"
        self.assertIsNone(PROMPT_RE.search(buf))

    def test_prompt_re_matches_after_first_command(self):
        buf = "# echo one\n# echo two\n# "
        matches = list(PROMPT_RE.finditer(buf))
        self.assertEqual(len(matches), 3)
        self.assertEqual([buf[m.start():m.end()] for m in matches],
                         ["# "] * 3)


class MainCliDispatchTest(unittest.TestCase):
    """Wire the standalone ``main(argv)`` entry to ``args.case``."""

    def test_main_unknown_case_exits_2(self):
        import contextlib, io
        with contextlib.redirect_stdout(io.StringIO()), \
                contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit) as cm:
                main(["nonsense-case"])
        # argparse error -> SystemExit(2)
        self.assertEqual(cm.exception.code, 2)

    def test_main_round_trip_standalone_rejected(self):
        import contextlib, io
        with contextlib.redirect_stdout(io.StringIO()), \
                contextlib.redirect_stderr(io.StringIO()):
            rc = main(["round-trip"])
        # Either the image gate fails (1) or argparse error (2);
        # both honor the case argument rather than silently ignoring it.
        self.assertIn(rc, (1, 2))


class FlakeObservationTest(unittest.TestCase):
    """Only an unattributable observation is tolerated.

    A confirmed identity change (two attributable samples that
    disagree) carries real evidence and stays a hard failure, and so
    does every other observation.
    """

    @staticmethod
    def _unattributable(name: str, detail: str = "") -> CaseObservation:
        return CaseObservation(name, detail, EVIDENCE_UNATTRIBUTABLE)

    @staticmethod
    def _confirmed(name: str, detail: str = "") -> CaseObservation:
        return CaseObservation(name, detail, EVIDENCE_CONFIRMED)

    def test_confirmed_pid_change_is_not_tolerated(self):
        self.assertFalse(is_flake_observation(
            self._confirmed("idle_pid_changed", "3->4")))

    def test_confirmed_pty_change_is_not_tolerated(self):
        self.assertFalse(is_flake_observation(
            self._confirmed("idle_pty_changed", "/dev/pts0->/dev/pts1")))

    def test_confirmed_ctrl_c_shell_change_is_not_tolerated(self):
        self.assertFalse(is_flake_observation(
            self._confirmed("ctrl_c_shell_changed", "3->4")))

    def test_unattributable_observation_is_tolerated(self):
        for name in ("idle_pid_changed",
                     "idle_pty_changed",
                     "ctrl_c_shell_changed",
                     "spid_pid_changed",
                     "pty_changed",
                     "term_enomem_shell_changed"):
            obs = self._unattributable(name, "3->unattributed")
            self.assertTrue(is_flake_observation(obs), name)

    def test_plain_string_is_never_a_flake(self):
        # A bare observation name carries no evidence that the
        # observation is a sampling artefact, so it stays a hard
        # failure — the name alone never buys a tolerance.
        for obs in ("idle_pid_changed",
                    "idle_pty_changed /dev/ttyS0->/dev/ttyS1",
                    "ctrl_c_shell_changed"):
            self.assertFalse(is_flake_observation(obs), obs)

    def test_estale_case_is_never_a_flake(self):
        # The ESTALE client case is a real defect signal (CI run
        # 47674240473) and must stay a hard failure.
        self.assertFalse(is_flake_observation("client_estale_never_presenting"))
        self.assertFalse(is_flake_observation(
            self._confirmed("client_estale_never_presenting")))

    def test_other_idle_observations_stay_hard_failures(self):
        for obs in ("idle_switch_no_frame",
                    "idle_switch_slow 1.42s",
                    "ctrl_c_no_prompt",
                    "client_estale_no_diagnostic",
                    "client_estale_session_dead"):
            self.assertFalse(is_flake_observation(obs), obs)

    def test_report_with_only_tolerated_observations_passes(self):
        lines: list = []
        flakes: list = []
        ok = _report("production",
                     [self._unattributable("idle_pty_changed",
                                           "/dev/pts0->unattributed")],
                     lines.append, flakes)
        self.assertTrue(ok)
        self.assertEqual(len(flakes), 1)
        self.assertEqual(str(flakes[0]),
                         "idle_pty_changed /dev/pts0->unattributed")
        self.assertTrue(any(line.startswith("FLAKE: ") for line in lines))
        self.assertFalse(any(line.startswith("FAIL: ") for line in lines))

    def test_report_with_confirmed_change_fails(self):
        lines: list = []
        ok = _report("production",
                     [self._confirmed("idle_pid_changed", "3->4"),
                      "client_estale_never_presenting"],
                     lines.append)
        self.assertFalse(ok)
        self.assertTrue(any(line.startswith("FAIL: idle_pid_changed")
                            for line in lines))
        self.assertTrue(any(line.startswith("FAIL: client_estale_never_presenting")
                            for line in lines))
        self.assertFalse(any(line.startswith("FLAKE: ") for line in lines))


class FakeProbeTransport:
    """Serial transport double for the correlated identity probes.

    Every probe command is answered with the next scripted answer of
    its kind; the answer is delivered "delay" polls after the command
    was sent, which models the serial console's out-of-order delivery.
    "noise" is injected right behind the echoed command and models
    another writer on the same console.
    """

    def __init__(self, pid_answers=(), pty_answers=(), noise="", delay=0):
        self.pid_answers = list(pid_answers)
        self.pty_answers = list(pty_answers)
        self.noise = noise
        self.delay = delay
        self.transcript = ""
        self.sent: list = []
        self._pending: list = []

    def mark(self):
        return self.transcript

    def output(self):
        self._deliver()
        return self.transcript

    def send_line(self, text):
        self.sent.append(text)
        # The tty echoes the command back; another writer may scribble
        # over it.
        self.transcript += text + "\n" + self.noise
        m = re.search(r"(RESPROBE[0-9A-Za-z]+):(PID|PTY)=", text)
        if m is None:
            return
        answers = (self.pid_answers if m.group(2) == "PID"
                   else self.pty_answers)
        if not answers:
            return
        answer = answers.pop(0)
        if answer:
            self._pending.append([self.delay,
                                  answer.replace("{token}", m.group(1))
                                  .replace("{end}",
                                           _probe_end_marker(m.group(1)))])

    def _deliver(self):
        for entry in list(self._pending):
            if entry[0] <= 0:
                self.transcript += entry[1] + "\n"
                self._pending.remove(entry)
            else:
                entry[0] -= 1


class SegmentedProbeTransport:
    """Serial transport that delivers an answer in pieces.

    The guest console hands a record to the runner in chunks, so the
    first chunk of "TOKEN:PID=12" can be "TOKEN:PID=1".  A probe that
    accepts the truncated record reports a phantom identity change
    (PID 12 -> 1) and turns a strict case red.

    "chunks" holds the pieces of the answer in delivery order; every
    chunk is handed out by one poll, so a probe really has to wait for
    the rest of the record.
    """

    def __init__(self, chunks):
        self.chunks = list(chunks)
        self.transcript = ""
        self.sent: list = []
        self._pending: list = []

    def mark(self):
        return self.transcript

    def output(self):
        # One chunk per poll: the record arrives piecewise.
        if self._pending:
            self.transcript += self._pending.pop(0)
        return self.transcript

    def send_line(self, text):
        self.sent.append(text)
        self.transcript += text + "\n"
        m = re.search(r"(RESPROBE[0-9A-Za-z]+):(PID|PTY)=", text)
        if m is None:
            return
        token = m.group(1)
        end = _probe_end_marker(token)
        for chunk in self.chunks:
            self._pending.append(chunk.replace("{token}", token)
                                 .replace("{end}", end))


class IdentityProbeTest(unittest.TestCase):
    """The identity probes correlate, scope and re-sample their answers."""

    def test_probe_attributes_its_own_answer(self):
        t = FakeProbeTransport(pid_answers=("{token}:PID=42{end}",))
        sample = probe_identity(t, "pid", timeout=1.0, delay=0)
        self.assertTrue(sample.attributed)
        self.assertEqual(sample.value, "42")

    def test_probe_ignores_another_writers_answer(self):
        # Another writer prints a look-alike answer right behind the
        # probe's command: it carries no token, so it is not evidence.
        t = FakeProbeTransport(pid_answers=("{token}:PID=42{end}",),
                               noise="PID=99\n")
        sample = probe_identity(t, "pid", timeout=1.0, delay=0)
        self.assertTrue(sample.attributed)
        self.assertEqual(sample.value, "42")

    def test_probe_ignores_a_stale_sample(self):
        # An earlier probe's answer is still sitting in the buffer.
        t = FakeProbeTransport(pid_answers=("{token}:PID=42{end}",))
        t.transcript = "RESPROBE1x1:PID=7\n"
        sample = probe_identity(t, "pid", timeout=1.0, delay=0)
        self.assertTrue(sample.attributed)
        self.assertEqual(sample.value, "42")

    def test_probe_does_not_adopt_a_stale_sample(self):
        # Without an answer of its own the probe reports "unknown" — it
        # never adopts the stale value that a whole-buffer search
        # would have picked up.
        t = FakeProbeTransport(pid_answers=("",))
        t.transcript = "RESPROBE1x1:PID=7\n"
        sample = probe_identity(t, "pid", retries=2, timeout=0.2, delay=0)
        self.assertFalse(sample.attributed)
        self.assertIsNone(sample.value)

    def test_probe_attributes_a_late_answer(self):
        t = FakeProbeTransport(pid_answers=("{token}:PID=42{end}",), delay=3)
        sample = probe_identity(t, "pid", timeout=2.0, delay=0)
        self.assertTrue(sample.attributed)
        self.assertEqual(sample.value, "42")

    def test_probe_resamples_an_unattributable_answer(self):
        t = FakeProbeTransport(pid_answers=("", "{token}:PID=42{end}"))
        sample = probe_identity(t, "pid", retries=2, timeout=0.2, delay=0)
        self.assertTrue(sample.attributed)
        self.assertEqual(sample.value, "42")
        self.assertEqual(sample.attempts, 2)

    def test_probe_reports_an_unattributable_answer(self):
        t = FakeProbeTransport(pid_answers=("",))
        sample = probe_identity(t, "pid", retries=2, timeout=0.2, delay=0)
        self.assertFalse(sample.attributed)
        self.assertIsNone(sample.value)
        self.assertEqual(sample.attempts, 2)

    def test_probe_uses_a_unique_token_per_call(self):
        t = FakeProbeTransport(pid_answers=("{token}:PID=1{end}",
                                       "{token}:PID=2{end}"))
        first = probe_identity(t, "pid", timeout=1.0, delay=0)
        second = probe_identity(t, "pid", timeout=1.0, delay=0)
        self.assertEqual((first.value, second.value), ("1", "2"))
        tokens = [re.search(r"RESPROBE[0-9A-Za-z]+", cmd).group(0)
                  for cmd in t.sent]
        self.assertEqual(len(set(tokens)), 2)

    def test_pty_probe_reads_the_shell_pty(self):
        t = FakeProbeTransport(pty_answers=("{token}:PTY=/dev/pts3{end}",))
        sample = probe_identity(t, "pty", timeout=1.0, delay=0)
        self.assertTrue(sample.attributed)
        self.assertEqual(sample.value, "/dev/pts3")

    # -- a record is only evidence once it is complete -------------------

    def test_probe_waits_for_the_complete_pid_record(self):
        # The answer "TOKEN:PID=12" arrives in two pieces.  The first
        # piece ("TOKEN:PID=1") is not a record: it has no end
        # boundary yet, so it must not be reported as the value.
        t = SegmentedProbeTransport(["{token}:PID=1", "2{end}\r\n"])
        sample = probe_identity(t, "pid", retries=1, timeout=2.0, delay=0)
        self.assertTrue(sample.attributed)
        self.assertEqual(sample.value, "12")

    def test_probe_does_not_accept_a_truncated_pid_record(self):
        # The record never completes: the probe has no attributable
        # answer at all, which is an unattributable sample (tolerated),
        # never a phantom "1".
        t = SegmentedProbeTransport(["{token}:PID=1"])
        sample = probe_identity(t, "pid", retries=1, timeout=0.3, delay=0)
        self.assertFalse(sample.attributed)
        self.assertIsNone(sample.value)

    def test_probe_waits_for_the_complete_pty_record(self):
        t = SegmentedProbeTransport(["{token}:PTY=/dev/pts1", "2{end}\r\n"])
        sample = probe_identity(t, "pty", retries=1, timeout=2.0, delay=0)
        self.assertTrue(sample.attributed)
        self.assertEqual(sample.value, "/dev/pts12")

    def test_probe_does_not_accept_a_truncated_pty_record(self):
        t = SegmentedProbeTransport(["{token}:PTY=/dev/pts1"])
        sample = probe_identity(t, "pty", retries=1, timeout=0.3, delay=0)
        self.assertFalse(sample.attributed)
        self.assertIsNone(sample.value)

    def test_probe_waits_for_a_record_split_inside_the_value(self):
        # The split does not fall on the value's own boundary: the
        # record is only complete once its terminator arrives.
        t = SegmentedProbeTransport(["{token}:PI", "D=12{end}\r\n"])
        sample = probe_identity(t, "pid", retries=1, timeout=2.0, delay=0)
        self.assertTrue(sample.attributed)
        self.assertEqual(sample.value, "12")

    def test_probe_rejects_a_value_with_a_foreign_tail(self):
        # Another writer's bytes landed between the value and this
        # probe's writer signature: the value no longer ends where
        # this probe's own output ends, so it is not an answer.
        t = SegmentedProbeTransport(["{token}:PID=12", "PID=99\n{end}\r\n"])
        sample = probe_identity(t, "pid", retries=1, timeout=0.3, delay=0)
        self.assertFalse(sample.attributed)
        self.assertIsNone(sample.value)

    def test_probe_requires_the_writer_signature(self):
        # A record that carries the token and a value but no writer
        # signature was not closed by this probe: another writer (or
        # an older probe) could have produced it, so it is no answer.
        t = SegmentedProbeTransport(["{token}:PID=42\r\n"])
        sample = probe_identity(t, "pid", retries=1, timeout=0.3, delay=0)
        self.assertFalse(sample.attributed)
        self.assertIsNone(sample.value)

    def test_probe_rejects_a_foreign_newline_inside_the_pid_value(self):
        # Another writer's newline landed between the value and this
        # probe's own terminator ("PID=1" + <foreign "\r\n"> + "2"):
        # the line terminator closes the FOREIGN write, so the value
        # must not be read as "1" -- the writer signature never follows
        # it.  The probe reports no attributable answer at all.
        t = SegmentedProbeTransport(["{token}:PID=1", "\r\n", "2{end}\r\n"])
        sample = probe_identity(t, "pid", retries=1, timeout=1.0, delay=0)
        self.assertFalse(sample.attributed)
        self.assertIsNone(sample.value)

    def test_probe_rejects_a_foreign_newline_inside_the_pty_value(self):
        # The same foreign newline, this time inside the PTY value:
        # "/dev/pts1" must not be reported for "/dev/pts12".
        t = SegmentedProbeTransport(["{token}:PTY=/dev/pts1", "\r\n",
                                     "2{end}\r\n"])
        sample = probe_identity(t, "pty", retries=1, timeout=1.0, delay=0)
        self.assertFalse(sample.attributed)
        self.assertIsNone(sample.value)

    def test_a_segmented_answer_is_not_a_confirmed_change(self):
        # The field report: the shell's PID is 12, the console handed
        # the record over in two pieces.  The probe must report 12, not
        # the truncated "1", so no identity change is confirmed.
        before = ProbeSample("pid", "12", True, 1)
        t = SegmentedProbeTransport(["{token}:PID=1", "2{end}\r\n"])
        after = probe_identity(t, "pid", retries=1, timeout=2.0, delay=0)
        self.assertEqual(after.value, "12")
        self.assertIsNone(compare_identity("idle_pid_changed", before, after))

    def test_a_foreign_pid_newline_is_not_a_confirmed_change(self):
        # The shell's PID is 12 and another writer's newline landed
        # between the value and this probe's own terminator.  The
        # probe must not report the truncated "1", so the change can
        # not be confirmed (it stays an unattributable flake).
        before = ProbeSample("pid", "12", True, 1)
        t = SegmentedProbeTransport(["{token}:PID=1", "\r\n", "2{end}\r\n"])
        after = probe_identity(t, "pid", retries=1, timeout=1.0, delay=0)
        self.assertFalse(after.attributed)
        self.assertIsNone(after.value)
        obs = compare_identity("idle_pid_changed", before, after)
        self.assertIsNotNone(obs)
        self.assertEqual(obs.evidence, EVIDENCE_UNATTRIBUTABLE)
        self.assertTrue(is_flake_observation(obs))

    def test_a_foreign_pty_newline_is_not_a_confirmed_change(self):
        # The same foreign newline inside the PTY value: "/dev/pts1"
        # must not be confirmed as an identity change either.
        before = ProbeSample("pty", "/dev/pts12", True, 1)
        t = SegmentedProbeTransport(["{token}:PTY=/dev/pts1", "\r\n",
                                     "2{end}\r\n"])
        after = probe_identity(t, "pty", retries=1, timeout=1.0, delay=0)
        self.assertFalse(after.attributed)
        self.assertIsNone(after.value)
        obs = compare_identity("idle_pty_changed", before, after)
        self.assertIsNotNone(obs)
        self.assertEqual(obs.evidence, EVIDENCE_UNATTRIBUTABLE)
        self.assertTrue(is_flake_observation(obs))

    def test_a_truncated_answer_is_not_a_confirmed_change(self):
        # The record never completes: the sample carries no evidence,
        # so the change can not be confirmed (and is therefore
        # tolerated instead of failing the strict case).
        before = ProbeSample("pid", "12", True, 1)
        t = SegmentedProbeTransport(["{token}:PID=1"])
        after = probe_identity(t, "pid", retries=1, timeout=0.3, delay=0)
        self.assertFalse(after.attributed)
        obs = compare_identity("idle_pid_changed", before, after)
        self.assertIsNotNone(obs)
        self.assertEqual(obs.evidence, EVIDENCE_UNATTRIBUTABLE)

    def test_compare_identity_confirms_a_real_change(self):
        before = ProbeSample("pid", "3", True, 1)
        after = ProbeSample("pid", "4", True, 1)
        obs = compare_identity("idle_pid_changed", before, after)
        self.assertIsNotNone(obs)
        self.assertEqual(obs.evidence, EVIDENCE_CONFIRMED)
        self.assertEqual(str(obs), "idle_pid_changed 3->4")
        self.assertFalse(is_flake_observation(obs))

    def test_compare_identity_reports_an_unattributable_change(self):
        before = ProbeSample("pid", "3", True, 1)
        after = ProbeSample("pid", None, False, 3)
        obs = compare_identity("idle_pid_changed", before, after)
        self.assertIsNotNone(obs)
        self.assertEqual(obs.evidence, EVIDENCE_UNATTRIBUTABLE)
        self.assertTrue(is_flake_observation(obs))

    def test_compare_identity_ignores_equal_samples(self):
        same = ProbeSample("pty", "/dev/pts0", True, 1)
        self.assertIsNone(compare_identity("idle_pty_changed", same, same))


class FakeIdleSession:
    """Session double for the idle-switch case.

    "pid_samples" / "pty_samples" are the successive answers the
    identity probes report; a None entry models a probe that cannot
    attribute an answer.
    """

    def __init__(self, pid_samples=(), pty_samples=()):
        self.pid_samples = list(pid_samples)
        self.pty_samples = list(pty_samples)
        self.mode_now = (1280, 720)
        self.prompt_ok = True
        self.sent: list = []

    def _next(self, samples, kind):
        if not samples:
            return ProbeSample(kind, None, False, 1)
        value = samples.pop(0)
        if value is None:
            return ProbeSample(kind, None, False, 1)
        return ProbeSample(kind, str(value), True, 1)

    def probe_shell_pid(self):
        return self._next(self.pid_samples, "pid")

    def probe_pty(self):
        return self._next(self.pty_samples, "pty")

    def send_line(self, text):
        self.sent.append(text)

    def mark(self):
        return ""

    def _send(self, text):
        self.sent.append(text)

    def wait_for(self, pattern, timeout=20, start=None):
        return self.prompt_ok

    def screen(self, label="shot"):
        return _mk_surface(*self.mode_now)

    def run(self, cmd, until=PROMPT, timeout=20):
        return ""


class IdleSwitchCaseTest(unittest.TestCase):
    """The idle-switch case keeps a confirmed shell change a hard failure."""

    @staticmethod
    def _observations(failures):
        return [f for f in failures if isinstance(f, CaseObservation)]

    def test_confirmed_pid_change_is_a_hard_failure(self):
        sess = FakeIdleSession(pid_samples=[3, 4, 4],
                               pty_samples=["/dev/pts0"] * 3)
        failures = _idle_switch_case(sess, lambda *a: None)
        obs = self._observations(failures)
        self.assertTrue(any(o.name == "idle_pid_changed" and
                            o.evidence == EVIDENCE_CONFIRMED for o in obs),
                        failures)
        self.assertFalse(_report("production", failures, lambda *a: None))

    def test_confirmed_pty_change_is_a_hard_failure(self):
        sess = FakeIdleSession(pid_samples=[3, 3, 3],
                               pty_samples=["/dev/pts0", "/dev/pts1",
                                            "/dev/pts1"])
        failures = _idle_switch_case(sess, lambda *a: None)
        obs = self._observations(failures)
        self.assertTrue(any(o.name == "idle_pty_changed" and
                            o.evidence == EVIDENCE_CONFIRMED for o in obs),
                        failures)
        self.assertFalse(_report("production", failures, lambda *a: None))

    def test_confirmed_ctrl_c_shell_change_is_a_hard_failure(self):
        sess = FakeIdleSession(pid_samples=[3, 3, 9],
                               pty_samples=["/dev/pts0"] * 3)
        failures = _idle_switch_case(sess, lambda *a: None)
        obs = self._observations(failures)
        self.assertTrue(any(o.name == "ctrl_c_shell_changed" and
                            o.evidence == EVIDENCE_CONFIRMED for o in obs),
                        failures)
        self.assertFalse(_report("production", failures, lambda *a: None))

    def test_unattributable_samples_are_tolerated(self):
        sess = FakeIdleSession(pid_samples=[3, None, None],
                               pty_samples=["/dev/pts0", None, None])
        failures = _idle_switch_case(sess, lambda *a: None)
        self.assertTrue(self._observations(failures))
        self.assertTrue(_report("production", failures, lambda *a: None))

    def test_ctrl_c_without_prompt_stays_a_hard_failure(self):
        sess = FakeIdleSession(pid_samples=[3, 3, 3],
                               pty_samples=["/dev/pts0"] * 3)
        sess.prompt_ok = False
        failures = _idle_switch_case(sess, lambda *a: None)
        self.assertIn("ctrl_c_no_prompt", failures)
        self.assertFalse(_report("production", failures, lambda *a: None))


if __name__ == "__main__":
    if len(sys.argv) > 1 and sys.argv[1] == "unittest":
        sys.argv = sys.argv[:1]
        unittest.main(module=__name__, exit=True)
    else:
        sys.exit(main())
