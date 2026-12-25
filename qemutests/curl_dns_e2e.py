#!/usr/bin/env python3
"""Dual-architecture CURL-2 IPv4 DNS acceptance runner.

Task 3 provides the evidence validators; Task 4 wires the QEMU session,
isolated Ethernet fixture, report archive, and CLI around them.
"""

from __future__ import annotations

import re

from qemutests.curl_dns_service import DnsService, Network
from qemutests.harness.proto_v2 import TestChanResult

SILENT_MS_MIN = 4500
SILENT_MS_MAX = 7000
SUITE_ID = "curl-dns"

_EXPECTED_QUERIES = (
    ("web.os01.test", "a"),
    ("missing.os01.test", "nxdomain"),
    ("silent.os01.test", "drop"),
)

_ELAPSED_RE = re.compile(r"^[0-9]+$")


def _elapsed(value: str) -> int | None:
    if not _ELAPSED_RE.match(value):
        return None
    return int(value)


def _validate_output(output: str) -> list[str]:
    errors: list[str] = []
    if "\r" in output:
        errors.append("probe output contains carriage returns")
        return errors
    lines = output.splitlines()
    if len(lines) != 5:
        errors.append(f"probe output must have exactly 5 lines, got {len(lines)}")
        return errors

    def fields(line: str, expected_count: int, name: str) -> list[str] | None:
        parts = line.split(" ")
        if len(parts) != expected_count or any(part == "" for part in parts):
            errors.append(f"malformed {name} output line: {line!r}")
            return None
        return parts

    dhcp = fields(lines[0], 3, "dhcp")
    if dhcp is not None:
        if dhcp[0] != "dhcp" or dhcp[1] != "10.0.2.20" or dhcp[2] != "PASS":
            errors.append(f"unexpected dhcp line: {lines[0]!r}")

    specs = (
        ("literal", 0, "192.0.2.10", 80),
        ("a", 0, "10.0.2.2", 80),
        ("missing", -2, "-", 0),
        ("silent", -3, "-", 0),
    )
    for index, (name, expected_rc, expected_addr, expected_port) in enumerate(specs, start=1):
        parts = fields(lines[index], 6, name)
        if parts is None:
            continue
        got_name, got_rc, got_elapsed, got_addr, got_port, status = parts
        if got_name != name:
            errors.append(f"expected {name} line, got {got_name!r}")
        if got_rc != str(expected_rc):
            errors.append(f"{name}: unexpected return code {got_rc!r}")
        elapsed = _elapsed(got_elapsed)
        if elapsed is None:
            errors.append(f"{name}: elapsed must be a non-negative integer, got {got_elapsed!r}")
        elif name == "silent" and not (
            SILENT_MS_MIN <= elapsed <= SILENT_MS_MAX
        ):
            errors.append(
                f"silent: elapsed {elapsed} ms outside "
                f"{SILENT_MS_MIN}-{SILENT_MS_MAX} ms window"
            )
        if got_addr != expected_addr:
            errors.append(f"{name}: address {got_addr!r} != {expected_addr!r}")
        if got_port != str(expected_port):
            errors.append(f"{name}: port {got_port!r} != {expected_port}")
        if status != "PASS":
            errors.append(f"{name}: status {status!r} != 'PASS'")
    return errors


def _validate_events(result: TestChanResult) -> list[str]:
    errors: list[str] = []
    payloads = [ev.payload for ev in result.events]
    if len(payloads) < 6:
        return [f"event stream too short: {len(payloads)} event(s)"]

    index = 0
    start = payloads[index]
    if start.get("ev") != "start" or start.get("id") != SUITE_ID:
        errors.append(f"first event must be start id={SUITE_ID}, got {start!r}")
    index += 1

    select = payloads[index]
    if (
        select.get("ev") != "select"
        or select.get("id") != "dns"
        or not (select.get("req") is True or select.get("req") == 1)
    ):
        errors.append(f"second event must be required select for dns, got {select!r}")
    index += 1

    begin = payloads[index]
    if begin.get("ev") != "begin" or begin.get("id") != "dns":
        errors.append(f"expected begin id=dns, got {begin!r}")
    index += 1

    expected_chunk = 0
    output_chunks: list[str] = []
    while index < len(payloads) and payloads[index].get("ev") == "output":
        out = payloads[index]
        if out.get("id") != "dns":
            errors.append(f"output event id must be dns, got {out.get('id')!r}")
        if out.get("stream") != "stdout":
            errors.append(f"output event stream must be stdout, got {out.get('stream')!r}")
        if out.get("chunk") != expected_chunk:
            errors.append(
                f"output chunk {out.get('chunk')!r} out of order, expected {expected_chunk}"
            )
        data = out.get("data")
        if not isinstance(data, str):
            errors.append("output event data must be a string")
        else:
            output_chunks.append(data)
        if out.get("truncated"):
            errors.append("output event is marked truncated")
        expected_chunk += 1
        index += 1
    if expected_chunk == 0:
        errors.append("missing output events")

    if index >= len(payloads):
        errors.append("missing pass/end events after output")
        return errors
    pass_ev = payloads[index]
    if pass_ev.get("ev") != "pass" or pass_ev.get("id") != "dns":
        errors.append(f"expected pass id=dns, got {pass_ev!r}")
    index += 1

    if index >= len(payloads):
        errors.append("missing end event")
        return errors
    end = payloads[index]
    if end.get("ev") != "end" or end.get("id") != SUITE_ID:
        errors.append(f"expected end id={SUITE_ID}, got {end!r}")
    if end.get("rc") != 0:
        errors.append(f"end rc must be 0, got {end.get('rc')!r}")
    index += 1

    if index != len(payloads):
        errors.append(f"unexpected trailing event(s): {payloads[index:]!r}")
    if "".join(output_chunks) != result.outputs.get("dns", ""):
        errors.append("output chunks do not match concatenated dns output")
    return errors


def validate_guest(result: TestChanResult) -> list[str]:
    """Validate a @OS01EV v2 guest result for the CURL-2 probe."""
    errors: list[str] = []
    if not result.ok:
        details = "; ".join(f"{e.kind}:{e.detail}" for e in result.errors)
        errors.append(
            "testchan result not ok "
            f"(failure_class={result.failure_class}, failed={result.failed}, "
            f"errors={details or 'none'})"
        )
    if not result.ended:
        errors.append("missing end event")
    if result.selected_required != {"dns"}:
        errors.append(f"required steps must be exactly ['dns'], got {sorted(result.selected_required)}")
    if result.selected_optional:
        errors.append(f"unexpected optional steps: {sorted(result.selected_optional)}")
    if result.passed != ["dns"]:
        errors.append(f"passed steps must be exactly ['dns'], got {result.passed}")
    if result.failed:
        errors.append(f"failed steps: {result.failed}")
    if result.skipped:
        errors.append(f"skipped steps: {result.skipped}")
    if result.output_truncated:
        errors.append(f"truncated output for steps: {sorted(result.output_truncated)}")
    if result.errors:
        errors.append(
            "protocol errors: "
            + "; ".join(f"{e.kind}:{e.detail}" for e in result.errors)
        )
    output = result.outputs.get("dns")
    if output is None:
        errors.append("missing dns step output")
    else:
        errors.extend(_validate_output(output))
    errors.extend(_validate_events(result))
    return errors


def validate_network(network: Network, errors: list[str]) -> list[str]:
    """Validate host-side DHCP/DNS service evidence for the run."""
    out: list[str] = []
    for message in errors or []:
        out.append(f"service error: {message}")
    net_errors = getattr(network, "errors", None) or []
    for message in net_errors:
        out.append(f"network error: {message}")
    if getattr(network, "acks", 0) < 1:
        out.append("missing DHCP ACK evidence")
    queries = getattr(network, "queries", []) or []
    if len(queries) != len(_EXPECTED_QUERIES):
        out.append(
            f"expected {len(_EXPECTED_QUERIES)} DNS queries, got {len(queries)}: "
            f"{[(q.name, q.action) for q in queries]}"
        )
    for index, (query, (name, action)) in enumerate(zip(queries, _EXPECTED_QUERIES)):
        if query.name != name:
            out.append(f"query {index} name {query.name!r} != {name!r}")
        if query.action != action:
            out.append(f"query {index} ({name}) action {query.action!r} != {action!r}")
    return out
