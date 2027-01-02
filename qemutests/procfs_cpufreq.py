#!/usr/bin/env python3
"""Validator for /proc/cpufreq Version 1 snapshots (CPUFREQ-S0).

Shared by the x86_64 monitor QEMU suite and the aarch64 ACPI QEMU E2E
runner so both architectures enforce the same wire contract:

  * ``ls -l /proc/cpufreq`` reports ``st_size >= bytes_read`` for the
    ``cat /proc/cpufreq`` payload;
  * ``Version: 1`` and all six required header keys are present;
  * ``CpuCount`` matches the emitted contiguous ``cpu<N>:`` lines;
  * per-CPU state/reason (and optional source/GAS space) expectations;
  * zero lockdep-violation / kernel-panic diagnostics in the transcript.
"""

from __future__ import annotations

from dataclasses import dataclass, field
import re

BEGIN_MARKER = "CPFREQ_BEGIN"
MID_MARKER = "CPFREQ_MID"
END_MARKER = "CPFREQ_END"

# Expanded by the guest shell; the echoed command line contains only
# ``${M}_BEGIN`` so the literal markers below come from the output alone.
SHELL_DUMP_CMD = (
    "M=CPFREQ; echo ${M}_BEGIN; ls -l /proc/cpufreq; "
    "echo ${M}_MID; cat /proc/cpufreq; echo ${M}_END"
)

FATAL_DIAGNOSTICS = (
    "[lockdep] VIOLATION",
    "[kernel panic] ",
)

HEADER_KEYS = (
    "Version",
    "SampleNs",
    "Backend",
    "TscInvariant",
    "Arat",
    "CpuCount",
)

CPU_KEYS = (
    "online",
    "state",
    "reason",
    "source",
    "cpc_space",
    "cur_khz",
    "base_khz",
    "min_khz",
    "max_khz",
    "sampled_ns",
)

_VALID_TRI = {"0", "1", "na"}
_CPU_RE = re.compile(r"^cpu(\d+):[ \t]+(.*)$")
_LS_CPUFREQ_RE = re.compile(r"\s(\d+)\s+/proc/cpufreq\s*$")
_ANSI_RE = re.compile(r"\x1b\[[0-9;?]*[ -/]*[@-~]")


@dataclass
class CpuSnapshot:
    cpu_id: int
    online: int
    state: str
    reason: str
    source: str
    cpc_space: str
    cur_khz: int
    base_khz: int
    min_khz: int
    max_khz: int
    sampled_ns: int


@dataclass
class CpufreqSnapshot:
    sampled_ns: int
    backend: str
    tsc_invariant: str
    arat: str
    ncpu: int
    cpus: dict[int, CpuSnapshot] = field(default_factory=dict)


@dataclass
class CpufreqDump:
    st_size: int
    bytes_read: int
    snapshot: CpufreqSnapshot


def _normalize(text: str) -> str:
    return _ANSI_RE.sub("", text.replace("\r", ""))


def _parse_u64(value: str, key: str) -> int:
    if not value.isdigit():
        raise ValueError(f"{key} is not an unsigned decimal: {value!r}")
    n = int(value, 10)
    if n > 0xFFFFFFFFFFFFFFFF:
        raise ValueError(f"{key} overflows uint64: {value!r}")
    return n


def _parse_u32(value: str, key: str) -> int:
    n = _parse_u64(value, key)
    if n > 0xFFFFFFFF:
        raise ValueError(f"{key} overflows uint32: {value!r}")
    return n


def parse_cpufreq_text(text: str) -> CpufreqSnapshot:
    """Strictly parse a ``Version: 1`` /proc/cpufreq payload."""
    headers: dict[str, str] = {}
    raw_rows: dict[int, dict[str, str]] = {}
    seen_order: list[int] = []

    for raw_line in text.splitlines():
        line = raw_line.strip()
        if not line:
            continue
        m_cpu = _CPU_RE.match(line)
        if m_cpu:
            idx = int(m_cpu.group(1), 10)
            if idx in raw_rows:
                raise ValueError(f"duplicate cpu{idx}: line")
            fields: dict[str, str] = {}
            for token in m_cpu.group(2).split():
                if "=" not in token:
                    raise ValueError(f"cpu{idx}: malformed field {token!r}")
                key, value = token.split("=", 1)
                if not key or not value:
                    raise ValueError(f"cpu{idx}: malformed field {token!r}")
                if key in fields:
                    raise ValueError(f"cpu{idx}: duplicate key {key!r}")
                fields[key] = value
            missing = [k for k in CPU_KEYS if k not in fields]
            if missing:
                raise ValueError(f"cpu{idx}: missing fields {missing}")
            raw_rows[idx] = fields
            seen_order.append(idx)
            continue

        if ":" not in line:
            raise ValueError(f"malformed line: {line!r}")
        key, value = line.split(":", 1)
        key = key.strip()
        value = value.strip()
        if key in headers:
            raise ValueError(f"duplicate header key {key!r}")
        headers[key] = value

    missing = [k for k in HEADER_KEYS if k not in headers]
    if missing:
        raise ValueError(f"missing header keys {missing}")
    if headers["Version"] != "1":
        raise ValueError(f"unsupported Version: {headers['Version']!r}")
    if not headers["Backend"]:
        raise ValueError("empty Backend")
    if headers["TscInvariant"] not in _VALID_TRI:
        raise ValueError(f"invalid TscInvariant: {headers['TscInvariant']!r}")
    if headers["Arat"] not in _VALID_TRI:
        raise ValueError(f"invalid Arat: {headers['Arat']!r}")

    sampled_ns = _parse_u64(headers["SampleNs"], "SampleNs")
    ncpu = _parse_u32(headers["CpuCount"], "CpuCount")
    if ncpu > 64:
        raise ValueError(f"CpuCount exceeds 64: {ncpu}")
    if len(raw_rows) != ncpu:
        raise ValueError(
            f"CpuCount {ncpu} != emitted cpu line count {len(raw_rows)}")
    if sorted(seen_order) != list(range(ncpu)):
        raise ValueError(f"cpu ids are not contiguous 0..{ncpu - 1}")

    cpus: dict[int, CpuSnapshot] = {}
    for idx in range(ncpu):
        fields = raw_rows[idx]
        online = _parse_u32(fields["online"], f"cpu{idx}.online")
        if online not in (0, 1):
            raise ValueError(f"cpu{idx}.online must be 0/1, got {online}")
        cpus[idx] = CpuSnapshot(
            cpu_id=idx,
            online=online,
            state=fields["state"],
            reason=fields["reason"],
            source=fields["source"],
            cpc_space=fields["cpc_space"],
            cur_khz=_parse_u32(fields["cur_khz"], f"cpu{idx}.cur_khz"),
            base_khz=_parse_u32(fields["base_khz"], f"cpu{idx}.base_khz"),
            min_khz=_parse_u32(fields["min_khz"], f"cpu{idx}.min_khz"),
            max_khz=_parse_u32(fields["max_khz"], f"cpu{idx}.max_khz"),
            sampled_ns=_parse_u64(fields["sampled_ns"], f"cpu{idx}.sampled_ns"),
        )

    return CpufreqSnapshot(
        sampled_ns=sampled_ns,
        backend=headers["Backend"],
        tsc_invariant=headers["TscInvariant"],
        arat=headers["Arat"],
        ncpu=ncpu,
        cpus=cpus,
    )


def _marker_line_indices(lines: list[str], marker: str) -> list[int]:
    return [i for i, line in enumerate(lines) if line.strip() == marker]


def extract_cpufreq_dump(transcript: str) -> tuple[int, str, int]:
    """Return ``(st_size, cpufreq_text, bytes_read)`` from a transcript.

    Raises ``ValueError`` when the guest markers, the ``ls -l`` size, or
    the payload are missing/malformed.
    """
    lines = _normalize(transcript).splitlines()
    ends = _marker_line_indices(lines, END_MARKER)
    if not ends:
        raise ValueError(f"missing {END_MARKER} marker")
    end_i = ends[-1]
    mids = [i for i in _marker_line_indices(lines, MID_MARKER) if i < end_i]
    if not mids:
        raise ValueError(f"missing {MID_MARKER} marker")
    mid_i = mids[-1]
    begins = [i for i in _marker_line_indices(lines, BEGIN_MARKER) if i < mid_i]
    if not begins:
        raise ValueError(f"missing {BEGIN_MARKER} marker")
    begin_i = begins[-1]

    st_size = None
    for line in lines[begin_i + 1:mid_i]:
        if "/proc/cpufreq" not in line:
            continue
        m = _LS_CPUFREQ_RE.search(line.strip())
        if m:
            st_size = int(m.group(1), 10)
            break
    if st_size is None:
        raise ValueError("could not parse st_size from ls -l /proc/cpufreq")

    payload_lines = lines[mid_i + 1:end_i]
    payload = "\n".join(payload_lines)
    if payload_lines:
        payload += "\n"
    return st_size, payload, len(payload.encode("utf-8"))


def fatal_diagnostic_errors(transcript: str) -> list[str]:
    norm = transcript.replace("\r", "")
    return [
        f"fatal diagnostic detected: {marker!r}"
        for marker in FATAL_DIAGNOSTICS
        if marker in norm
    ]


def validate_cpufreq_dump(
    transcript: str,
    *,
    expected_state: str,
    expected_reason: str,
    expected_source: str | None = None,
    expected_cpc_space: str | None = None,
) -> list[str]:
    """Validate a captured /proc/cpufreq dump plus fatal diagnostics.

    Returns a list of failure reasons (empty == PASS).
    """
    errors = fatal_diagnostic_errors(transcript)
    try:
        st_size, payload, bytes_read = extract_cpufreq_dump(transcript)
        snap = parse_cpufreq_text(payload)
    except ValueError as exc:
        errors.append(f"cpufreq: {exc}")
        return errors

    if st_size < bytes_read:
        errors.append(
            f"cpufreq: st_size {st_size} < bytes_read {bytes_read}")
    if snap.ncpu == 0:
        errors.append("cpufreq: CpuCount is 0")

    for idx in range(snap.ncpu):
        cpu = snap.cpus[idx]
        if cpu.state != expected_state:
            errors.append(
                f"cpufreq: cpu{idx} state={cpu.state} (expected {expected_state})")
        if cpu.reason != expected_reason:
            errors.append(
                f"cpufreq: cpu{idx} reason={cpu.reason} (expected {expected_reason})")
        if expected_source is not None and cpu.source != expected_source:
            errors.append(
                f"cpufreq: cpu{idx} source={cpu.source} (expected {expected_source})")
        if expected_cpc_space is not None and cpu.cpc_space != expected_cpc_space:
            errors.append(
                f"cpufreq: cpu{idx} cpc_space={cpu.cpc_space} "
                f"(expected {expected_cpc_space})")
    return errors
