#!/usr/bin/env python3
"""Dual-architecture CURL-2 IPv4 DNS acceptance runner.

Task 3 provides the evidence validators; Task 4 wires the QEMU session,
isolated Ethernet fixture, report archive, and CLI around them.
"""

from __future__ import annotations

import argparse
import json
import re
import shutil
import sys
import time
from pathlib import Path
from typing import Callable

_ROOT = Path(__file__).resolve().parents[1]
if str(_ROOT) not in sys.path:
    sys.path.insert(0, str(_ROOT))

from qemutests.aarch64_uefi_smp import generate_diagnostic_dtb
from qemutests.boot_suite import file_sha256, write_suite_report
from qemutests.curl_dns_service import DnsService, Network
from qemutests.harness.machine import MachineProfile, MachineSession
from qemutests.harness.proto_v2 import TestChanResult
from qemutests.harness.result import RunArchive

SILENT_MS_MIN = 4500
SILENT_MS_MAX = 7000
SUITE_ID = "curl-dns"
DEFAULT_TIMEOUT_SECONDS = 120.0
SERVICE_JOIN_TIMEOUT = 10.0
POLL_INTERVAL = 0.1
PLAN_TEXT = "suite=curl-dns\nstep id=dns timeout=30 req=1 cmd=/bin/test_curl_dns\n"
PROFILE_TO_ARCH = {
    "x86_64-clang": "x86_64",
    "aarch64-clang": "aarch64",
}
SUITE_BY_ARCH = {
    "x86_64": "curl-dns-x86_64",
    "aarch64": "curl-dns-aarch64",
}
DTB_NET_ARGS = (
    "-global",
    "virtio-mmio.force-legacy=off",
    "-device",
    "virtio-net-device,netdev=net0",
    "-netdev",
    "user,id=net0,restrict=on",
)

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


def _validate_output(text: str) -> list[str]:
    errors: list[str] = []
    if "\r" in text:
        errors.append("probe output contains carriage returns")
        return errors
    lines = text.splitlines()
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
    step_output = result.outputs.get("dns")
    if step_output is None:
        errors.append("missing dns step output")
    else:
        errors.extend(_validate_output(step_output))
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


def _prepare_aarch64_firmware(firmware: str, run_dir: Path) -> str:
    src = Path(firmware)
    if not src.is_file():
        raise FileNotFoundError(f"firmware not found: {firmware}")
    dst = run_dir / "QEMU_EFI.fd"
    shutil.copyfile(src, dst)
    if src.stat().st_size < 64 * 1024 * 1024:
        with dst.open("r+b") as fh:
            fh.truncate(64 * 1024 * 1024)
    return str(dst)


def _fail_rc_errors(result: TestChanResult) -> list[str]:
    errors: list[str] = []
    for event in result.events:
        payload = event.payload
        if payload.get("ev") == "fail" and (
            payload.get("id") or payload.get("case")
        ) == "dns":
            rc = payload.get("rc")
            if rc == -1:
                errors.append(
                    "dns step failed with rc=-1 (probe abnormal exit or wait failure)"
                )
            elif rc == -2:
                errors.append("dns step failed with rc=-2 (step timeout)")
            else:
                errors.append(f"dns step failed with rc={rc!r}")
    return errors


def _dns_json(network: Network | None, service_errors: list[str]) -> dict:
    if network is None:
        return {"acks": 0, "queries": [], "errors": list(service_errors)}
    return {
        "acks": network.acks,
        "queries": [
            {
                "name": q.name,
                "txid": q.txid,
                "port": q.port,
                "action": q.action,
            }
            for q in network.queries
        ],
        "errors": list(network.errors) + list(service_errors),
    }


def run(
    args: argparse.Namespace,
    *,
    session_factory: Callable[..., MachineSession] = MachineSession,
    service_factory: Callable[[], DnsService] = DnsService,
) -> int:
    """Run one CURL-2 IPv4 DNS acceptance session and archive the report."""
    started = time.monotonic()
    arch = getattr(args, "arch", "")
    profile = getattr(args, "profile", "")
    expected_arch = PROFILE_TO_ARCH.get(profile)
    if expected_arch is None or expected_arch != arch or arch not in SUITE_BY_ARCH:
        print(
            f"[curl-dns-e2e] ERROR: profile {profile!r} does not match arch {arch!r}",
            file=sys.stderr,
        )
        return 1
    suite = SUITE_BY_ARCH[arch]
    timeout = float(getattr(args, "timeout", DEFAULT_TIMEOUT_SECONDS) or DEFAULT_TIMEOUT_SECONDS)
    try:
        archive = RunArchive.create(Path(args.build_dir), suite)
    except Exception as exc:  # noqa: BLE001
        print(f"[curl-dns-e2e] ERROR: failed to create run archive: {exc}", file=sys.stderr)
        return 1

    errors: list[str] = []
    image_sha_before = file_sha256(args.image)
    if image_sha_before is None:
        errors.append(f"source image missing or unreadable: {args.image}")

    session: MachineSession | None = None
    service: DnsService | None = None
    network: Network | None = None
    detb: str | None = None
    firmware_for_profile = args.firmware
    session_started = False
    forensics_captured = False

    def note_failure_before_stop(reason: str, panic_event: dict | None = None) -> None:
        nonlocal forensics_captured
        if (
            session is not None
            and session_started
            and not forensics_captured
            and hasattr(session, "capture_failure")
        ):
            session.capture_failure(reason, panic_event=panic_event)
            forensics_captured = True

    try:
        if not errors:
            if arch == "aarch64":
                firmware_for_profile = _prepare_aarch64_firmware(
                    args.firmware, archive.run_dir
                )
                detb = generate_diagnostic_dtb(
                    args.qemu,
                    str(archive.run_dir),
                    1,
                    ram_mib=512,
                    gic_version=2,
                    extra_qemu_args=DTB_NET_ARGS,
                )
            service = service_factory()
            port = service.start()
            if arch == "x86_64":
                extra_args = [
                    "-device",
                    "e1000,netdev=net0",
                    "-netdev",
                    f"socket,id=net0,connect=127.0.0.1:{port}",
                ]
                machine = "q35"
            else:
                extra_args = [
                    "-device",
                    "virtio-net-device,netdev=net0",
                    "-netdev",
                    f"socket,id=net0,connect=127.0.0.1:{port}",
                ]
                machine = None
            machine_profile = MachineProfile(
                arch=arch,
                firmware=firmware_for_profile,
                image=args.image,
                cpus=1,
                memory="512",
                snapshot=False,
                writable=True,
                pvpanic=True,
                no_shutdown=True,
                modern_virtio_mmio=(arch == "aarch64"),
                gic_version=2,
                dtb=detb,
                qemu_bin=args.qemu,
                machine=machine,
                plan_text=PLAN_TEXT,
                extra_qemu_args=extra_args,
            )
            session = session_factory(machine_profile, run_dir=archive.run_dir)
            session.start()
            session_started = True

            deadline = started + timeout
            end_event = None
            panic_event = None
            while True:
                if getattr(session, "qmp", None) is None:
                    errors.append("QMP unavailable (cannot monitor guest panic)")
                    note_failure_before_stop("QMP unavailable")
                    break
                try:
                    qmp_events = session.qmp.poll_events(timeout=0.0)
                except Exception as exc:  # noqa: BLE001
                    errors.append(f"QMP error: {exc!r}")
                    note_failure_before_stop(f"QMP error: {exc!r}")
                    break
                for qev in qmp_events or []:
                    if qev.get("event") == "GUEST_PANICKED":
                        panic_event = qev
                        break
                if panic_event is not None:
                    errors.append(
                        f"QMP GUEST_PANICKED event: {panic_event!r}"
                    )
                    note_failure_before_stop(
                        "QMP GUEST_PANICKED", panic_event=panic_event
                    )
                    break
                service_errors = list(getattr(service, "errors", []) or [])
                if service_errors:
                    errors.append(
                        "service error: " + "; ".join(service_errors)
                    )
                    note_failure_before_stop("service error")
                    break
                now = time.monotonic()
                if session.returncode is not None:
                    errors.append(
                        f"QEMU exited before end event (rc={session.returncode})"
                    )
                    note_failure_before_stop("QEMU exited before end event")
                    break
                if now >= deadline:
                    errors.append(
                        f"timed out waiting for testd end event after {timeout:g}s"
                    )
                    note_failure_before_stop("timed out waiting for testd end event")
                    break
                remaining = deadline - now
                event = session.wait_for_event(
                    "end", timeout=min(POLL_INTERVAL, max(0.0, remaining))
                )
                if event is not None:
                    end_event = event
                    break
            if end_event is not None:
                service_errors = list(getattr(service, "errors", []) or [])
                if service_errors:
                    errors.append(
                        "service error: " + "; ".join(service_errors)
                    )
                result = session.finish_testchan()
                errors.extend(validate_guest(result))
                errors.extend(_fail_rc_errors(result))
                if session.returncode is not None:
                    errors.append(
                        "QEMU exited before runner stop "
                        f"(rc={session.returncode})"
                    )
                if errors and not forensics_captured:
                    note_failure_before_stop("; ".join(errors))
    except Exception as exc:  # noqa: BLE001
        errors.append(f"runner error: {exc!r}")
        note_failure_before_stop(f"runner error: {exc!r}")
    finally:
        if service is not None:
            try:
                service.expect_shutdown()
            except Exception as exc:  # noqa: BLE001
                errors.append(f"service expect_shutdown failed: {exc!r}")
            network = getattr(service, "network", None)
        if session is not None:
            try:
                session.stop()
            except Exception as exc:  # noqa: BLE001
                errors.append(f"session stop failed: {exc!r}")
        if service is not None:
            if session_started:
                try:
                    service.join(SERVICE_JOIN_TIMEOUT)
                except Exception as exc:  # noqa: BLE001
                    errors.append(f"service join failed: {exc!r}")
            try:
                service.close()
            except Exception as exc:  # noqa: BLE001
                errors.append(f"service close failed: {exc!r}")
            if network is None:
                network = getattr(service, "network", None)

    if service is not None and network is not None:
        errors.extend(
            validate_network(
                network, list(getattr(service, "errors", []) or [])
            )
        )
    elif service is not None:
        errors.append("service reported no network state")
        errors.extend(
            validate_network(Network(), list(getattr(service, "errors", []) or []))
        )

    image_sha_after = file_sha256(args.image)
    if (
        image_sha_before is None
        or image_sha_after is None
        or image_sha_before != image_sha_after
    ):
        errors.append(
            "source image digest changed or missing "
            f"(before={image_sha_before}, after={image_sha_after})"
        )

    service_errors = list(getattr(service, "errors", []) or []) if service is not None else []
    try:
        (archive.run_dir / "dns.json").write_text(
            json.dumps(_dns_json(network, service_errors), indent=2) + "\n",
            encoding="utf-8",
        )
    except OSError as exc:
        errors.append(f"failed to write dns.json: {exc}")

    errors = list(dict.fromkeys(errors))
    ok = not errors
    argv = list(getattr(args, "argv", sys.argv))
    report_ok = write_suite_report(
        archive,
        suite=suite,
        argv=argv,
        profile=profile,
        session=session,
        started_monotonic=started,
        status="PASS" if ok else "FAIL",
        runner_exit_code=0 if ok else 1,
        errors=errors,
        cpu=1,
        memory_mib=512,
        firmware=args.firmware,
        image=args.image,
        image_sha256_before=image_sha_before,
        image_sha256_after=image_sha_after,
        failure_class=None if ok else "curl_dns_e2e_fail",
        proto_version=2,
    )
    if not report_ok:
        print(f"[curl-dns-e2e:{arch}] ERROR: failed to write result.json", file=sys.stderr)
        return 1
    if ok:
        print(f"[curl-dns-e2e:{arch}] PASS: {suite}")
        return 0
    for err in errors:
        print(f"[curl-dns-e2e:{arch}] FAIL: {err}", file=sys.stderr)
    return 1


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Run dual-architecture CURL-2 IPv4 DNS acceptance in QEMU."
    )
    parser.add_argument("--profile", required=True)
    parser.add_argument("--arch", choices=("x86_64", "aarch64"), required=True)
    parser.add_argument("--qemu", required=True)
    parser.add_argument("--firmware", required=True)
    parser.add_argument("--image", required=True)
    parser.add_argument("--build-dir", required=True)
    parser.add_argument("--timeout", type=float, default=DEFAULT_TIMEOUT_SECONDS)
    actual_argv = list(sys.argv[1:] if argv is None else argv)
    args = parser.parse_args(actual_argv)
    args.argv = [sys.argv[0], *actual_argv]
    return run(args)


if __name__ == "__main__":
    raise SystemExit(main())
