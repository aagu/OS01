#!/usr/bin/env python3
"""AArch64 full network E2E acceptance runner.

Boots the unmodified aarch64 product image from private writable copies
with modern virtio-mmio networking (`-global virtio-mmio.force-legacy=off`,
`virtio-net-device`, SLIRP DHCP starting at `10.0.2.20`, and inbound
`hostfwd=tcp:127.0.0.1:<port>-:10005`), drives `/bin/nettest` against the
shared host `NetworkServices`, and verifies `/proc/netstat` wakeup
attribution across three cases:

  up-irq   1 CPU, normal diagnostic DTB (`irq_mode=irq`): verifies all 11
           `/bin/nettest` cases, inbound `hostfwd` accept wakeup, stalled
           HTTP request + timeout, and non-zero IRQ wakeup/RX attribution.
  up-poll  1 CPU, diagnostic DTB with `virtio_mmio@` `interrupts` stripped
           via `dtc` (`irq_mode=poll` fallback): verifies all 11 cases run
           end-to-end with zero IRQ wakes/frames and positive periodic
           timer wakeup/RX attribution.
  smp-irq  2 CPUs, normal diagnostic DTB (`irq_mode=irq`): verifies
           secondary CPU bring-up and all 11 cases including blocking
           `poll`, `accept`, and signal interruption under SMP.
"""

import argparse
import hashlib
import json
import re
import shutil
import socket
import subprocess
import sys
import time
from pathlib import Path

_ROOT = Path(__file__).resolve().parents[1]
if str(_ROOT) not in sys.path:
    sys.path.insert(0, str(_ROOT))

from qemutests.aarch64_uefi_smp import generate_diagnostic_dtb  # noqa: E402
from qemutests.aarch64_user_runtime import (  # noqa: E402
    parse_product_boot_evidence,
    qemu_command,
)
from qemutests.harness.machine import MachineProfile, MachineSession  # noqa: E402
from qemutests.harness.proto_v2 import TestChanReader  # noqa: E402
from qemutests.net_services import NetworkServices  # noqa: E402

SUITE = "aarch64-network-e2e"
DEFAULT_TIMEOUT_SECONDS = 120.0
DRAIN_SECONDS = 1.5
PL011_CHUNK_BYTES = 8
PL011_CHUNK_DELAY_SECONDS = 0.05

CASES = {
    "up-irq": {"cpus": 1, "expected_irq_mode": "irq", "strip_virtio_irqs": False},
    "up-poll": {"cpus": 1, "expected_irq_mode": "poll", "strip_virtio_irqs": True},
    "smp-irq": {"cpus": 2, "expected_irq_mode": "irq", "strip_virtio_irqs": False},
}

REQUIRED_NETTEST_CASES = (
    "DHCP",
    "UDP",
    "DNS",
    "TCP",
    "tcp_nonblock",
    "shutdown",
    "wget",
    "socket_exit",
    "sock_eintr",
    "sock_accept_eintr",
    "sock_masked",
    "wget_stalled",
)

FATAL_RE = re.compile(
    r"(\bFATAL\b|\bPANIC\b|\bOops\b|kernel panic)",
    re.I,
)
MMIO_ETH0_IRQ_RE = re.compile(r"virtio-net-mmio: eth0 @.*\birq_mode=irq\b")
MMIO_ETH0_POLL_RE = re.compile(r"virtio-net-mmio: eth0 @.*\birq_mode=poll\b")
MMIO_POLL_FALLBACK_RE = re.compile(
    r"virtio-net-mmio:.*unavailable \(-22\); polling"
)
NETSTAT_KV_RE = re.compile(
    r"^(irq_wakes|timer_wakes|irq_rx_frames|timer_rx_frames)\s+(\d+)$"
)
NETSTAT_DEV_RE = re.compile(
    r"^dev\s+(\S+)\s+irq_mode=(\S+)\s+irq_count=(\d+)$"
)
VIRTIO_NODE_START_RE = re.compile(r"^\s*virtio_mmio@[0-9a-fA-F]+\s*\{\s*$")
INTERRUPTS_PROP_RE = re.compile(r"^\s*interrupts\s*=\s*<[^>]*>;\s*$")


def _lines(text: str) -> list[str]:
    return [line.rstrip("\r") for line in text.splitlines()]


def _first(lines: list[str], predicate):
    for index, line in enumerate(lines):
        if predicate(line):
            return index
    return None


def _sha256(path) -> str:
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def _reserve_loopback_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def _net_qemu_args(accept_host_port: int) -> tuple[str, ...]:
    return (
        "-global", "virtio-mmio.force-legacy=off",
        "-device", "virtio-net-device,netdev=net0",
        "-netdev",
        f"user,id=net0,dhcpstart=10.0.2.20,"
        f"hostfwd=tcp:127.0.0.1:{accept_host_port}-:10005",
    )


def strip_virtio_mmio_interrupts_dts(dts_text: str) -> tuple[str, int]:
    """Strip `interrupts = <...>;` from every `virtio_mmio@` node in DTS text.

    Returns `(patched_dts, stripped_count)`. Raises `RuntimeError` if no
    virtio-mmio interrupt properties were found.
    """
    out_lines: list[str] = []
    in_virtio_node = False
    brace_depth = 0
    stripped = 0

    for line in dts_text.splitlines(keepends=True):
        if not in_virtio_node:
            if VIRTIO_NODE_START_RE.match(line):
                in_virtio_node = True
                brace_depth = line.count("{") - line.count("}")
            out_lines.append(line)
            continue

        if brace_depth == 1 and INTERRUPTS_PROP_RE.match(line):
            stripped += 1
            continue

        brace_depth += line.count("{") - line.count("}")
        out_lines.append(line)
        if brace_depth <= 0:
            in_virtio_node = False
            brace_depth = 0

    if stripped == 0:
        raise RuntimeError(
            "no virtio_mmio@ interrupts properties found in diagnostic DTS"
        )
    return "".join(out_lines), stripped


def patch_dtb_strip_virtio_irqs(src_dtb: Path, out_dtb: Path) -> int:
    """Decompile `src_dtb`, strip virtio-mmio interrupts, and recompile."""
    dtc = shutil.which("dtc")
    if not dtc:
        raise RuntimeError("dtc is required to construct the up-poll DTB")

    decompiled = subprocess.run(
        [dtc, "-q", "-I", "dtb", "-O", "dts", str(src_dtb)],
        check=True,
        capture_output=True,
        text=True,
    )
    patched_dts, stripped = strip_virtio_mmio_interrupts_dts(decompiled.stdout)
    dts_path = out_dtb.with_suffix(".dts")
    dts_path.write_text(patched_dts, encoding="utf-8")
    subprocess.run(
        [dtc, "-q", "-I", "dts", "-O", "dtb", "-o", str(out_dtb), str(dts_path)],
        check=True,
        capture_output=True,
        text=True,
    )
    return stripped


def parse_netstat(text: str) -> dict:
    """Parse `/proc/netstat` output lines from serial text."""
    parsed: dict = {"devs": {}}
    for raw in _lines(text):
        line = raw.strip()
        kv_match = NETSTAT_KV_RE.match(line)
        if kv_match:
            parsed[kv_match.group(1)] = int(kv_match.group(2))
            continue
        dev_match = NETSTAT_DEV_RE.match(line)
        if dev_match:
            parsed["devs"][dev_match.group(1)] = {
                "irq_mode": dev_match.group(2),
                "irq_count": int(dev_match.group(3)),
            }
    return parsed


def validate_serial(text: str, case_name: str) -> list[str]:
    """Validate serial output for one E2E case (`up-irq`, `up-poll`, `smp-irq`)."""
    if case_name not in CASES:
        return [f"unknown case {case_name!r}"]

    spec = CASES[case_name]
    expected_irq_mode = spec["expected_irq_mode"]
    cpus = spec["cpus"]

    errors: list[str] = []
    lines = _lines(text)

    for line in lines:
        if FATAL_RE.search(line):
            errors.append(f"fatal/panic line observed: {line.strip()}")

    ok, boot_errors = parse_product_boot_evidence(text, check_shell_io=False)
    if not ok:
        errors.extend(boot_errors)

    if cpus > 1:
        for cpu_id in range(cpus):
            marker = f"[smp] cpu={cpu_id} online"
            if _first(lines, lambda ln, m=marker: m in ln) is None:
                errors.append(f"missing SMP bring-up marker '{marker}'")
        summary_marker = f"[smp] requested={cpus} online={cpus} status=PASS"
        if _first(lines, lambda ln: summary_marker in ln) is None:
            errors.append(f"missing SMP summary marker '{summary_marker}'")

    if expected_irq_mode == "irq":
        if _first(lines, lambda ln: MMIO_ETH0_IRQ_RE.search(ln) is not None) is None:
            errors.append("missing 'virtio-net-mmio: eth0 @ ... irq_mode=irq' line")
    else:
        if _first(lines, lambda ln: MMIO_POLL_FALLBACK_RE.search(ln) is not None) is None:
            errors.append(
                "missing 'virtio-net-mmio: ... unavailable (-22); polling' fallback line"
            )
        if _first(lines, lambda ln: MMIO_ETH0_POLL_RE.search(ln) is not None) is None:
            errors.append("missing 'virtio-net-mmio: eth0 @ ... irq_mode=poll' line")

    if _first(lines, lambda ln: ln.strip() == "net: stack online with 1 active adapter(s)") is None:
        errors.append("missing 'net: stack online with 1 active adapter(s)' line")

    dhcp_idx = _first(lines, lambda ln: ln.strip() == "[NET TEST] DHCP: PASS")
    result_idx = _first(
        lines,
        lambda ln: ln.strip() == "[NET TEST] RESULT: 12 passed, 0 failed",
    )
    any_result_idx = _first(
        lines,
        lambda ln: ln.strip().startswith("[NET TEST] RESULT:"),
    )
    if dhcp_idx is None:
        errors.append("missing '[NET TEST] DHCP: PASS'")
    if result_idx is None:
        errors.append("missing '[NET TEST] RESULT: 12 passed, 0 failed'")

    end_idx = result_idx if result_idx is not None else any_result_idx
    if dhcp_idx is not None and end_idx is not None:
        if dhcp_idx >= end_idx:
            errors.append("'[NET TEST] DHCP: PASS' must precede RESULT")
        else:
            segment = lines[dhcp_idx : end_idx + 1]
            for name in REQUIRED_NETTEST_CASES:
                marker = f"[NET TEST] {name}: PASS"
                if not any(ln.strip() == marker for ln in segment):
                    errors.append(f"missing '{marker}' in current nettest run")
            if not any(ln.strip() == "[NET TEST] accept_ready" for ln in segment):
                errors.append("missing '[NET TEST] accept_ready' in current nettest run")
            if not any("download timed out" in ln for ln in segment):
                errors.append(
                    "wget_stalled did not emit 'download timed out' in current run"
                )

    exit_hits = [
        ln.strip() for ln in lines if ln.strip().startswith("nettest-exit=")
    ]
    if "nettest-exit=0" not in exit_hits:
        errors.append("missing standalone 'nettest-exit=0' marker")
    bad_exits = [hit for hit in exit_hits if hit != "nettest-exit=0"]
    if bad_exits:
        errors.append(f"non-zero nettest exit observed: {bad_exits[0]}")

    if _first(lines, lambda ln: ln.strip() == "netstat-done") is None:
        errors.append("missing standalone 'netstat-done' marker")

    stats = parse_netstat(text)
    for key in ("irq_wakes", "timer_wakes", "irq_rx_frames", "timer_rx_frames"):
        if key not in stats:
            errors.append(f"missing /proc/netstat field '{key}'")

    eth0 = stats["devs"].get("eth0")
    if eth0 is None:
        errors.append("missing /proc/netstat device line for 'eth0'")
    elif all(
        k in stats
        for k in ("irq_wakes", "timer_wakes", "irq_rx_frames", "timer_rx_frames")
    ):
        if eth0["irq_mode"] != expected_irq_mode:
            errors.append(
                f"/proc/netstat eth0 irq_mode={eth0['irq_mode']!r}, "
                f"expected {expected_irq_mode!r}"
            )
        if expected_irq_mode == "irq":
            if eth0["irq_count"] <= 0:
                errors.append(
                    f"expected eth0 irq_count > 0 in irq mode, got {eth0['irq_count']}"
                )
            if stats["irq_wakes"] <= 0:
                errors.append(
                    f"expected irq_wakes > 0 in irq mode, got {stats['irq_wakes']}"
                )
            if stats["irq_rx_frames"] <= 0:
                errors.append(
                    f"expected irq_rx_frames > 0 in irq mode, got {stats['irq_rx_frames']}"
                )
        else:
            if eth0["irq_count"] != 0:
                errors.append(
                    f"expected eth0 irq_count == 0 in poll mode, got {eth0['irq_count']}"
                )
            if stats["irq_wakes"] != 0:
                errors.append(
                    f"expected irq_wakes == 0 in poll mode, got {stats['irq_wakes']}"
                )
            if stats["irq_rx_frames"] != 0:
                errors.append(
                    f"expected irq_rx_frames == 0 in poll mode, got {stats['irq_rx_frames']}"
                )
            if stats["timer_wakes"] <= 0:
                errors.append(
                    f"expected timer_wakes > 0 in poll mode, got {stats['timer_wakes']}"
                )
            if stats["timer_rx_frames"] <= 0:
                errors.append(
                    f"expected timer_rx_frames > 0 in poll mode, got {stats['timer_rx_frames']}"
                )

    return errors


def validate_host_evidence(host: dict | None) -> list[str]:
    """Validate host-side NetworkServices + hostfwd evidence."""
    errors: list[str] = []
    if host is None:
        return ["missing host network evidence record"]
    if host.get("error"):
        errors.append(f"host network service error: {host['error']}")
    if not host.get("accept_connected"):
        errors.append("host did not connect to inbound hostfwd accept port")
    if not host.get("stalled_http_requested"):
        errors.append("stalled HTTP endpoint did not receive a full request")
    return errors


def validate_run(
    serial_text: str, case_name: str, host: dict | None = None
) -> list[str]:
    errors = list(validate_serial(serial_text, case_name))
    errors.extend(validate_host_evidence(host))
    return errors


def _send_paced(session: MachineSession, payload: bytes) -> None:
    """Send bytes in <=8-byte chunks to avoid overflowing the 16-byte PL011 FIFO."""
    for offset in range(0, len(payload), PL011_CHUNK_BYTES):
        session.send(payload[offset : offset + PL011_CHUNK_BYTES])
        time.sleep(PL011_CHUNK_DELAY_SECONDS)


def _has_shell_prompt(text: str) -> bool:
    return text.endswith("# ") or "\n# " in text


def run_case(
    case_name: str, args, log_root: Path, source_digest: str
) -> tuple[list[str], dict]:
    """Boot one case (`up-irq`, `up-poll`, or `smp-irq`); return `(errors, artifacts)`."""
    spec = CASES[case_name]
    cpus = spec["cpus"]

    run_dir = log_root / f"case-{case_name}"
    run_dir.mkdir(parents=True, exist_ok=True)
    disk = run_dir / "disk.img"
    shutil.copyfile(args.image, disk)

    accept_host_port = _reserve_loopback_port()
    extra = _net_qemu_args(accept_host_port)

    dtb = Path(
        generate_diagnostic_dtb(
            args.qemu,
            str(run_dir),
            cpus,
            ram_mib=512,
            gic_version=2,
            extra_qemu_args=extra,
        )
    )
    stripped_irqs = 0
    if spec["strip_virtio_irqs"]:
        patched_dtb = run_dir / "virt-poll.dtb"
        stripped_irqs = patch_dtb_strip_virtio_irqs(dtb, patched_dtb)
        dtb = patched_dtb

    testchan_log = run_dir / "testchan.log"
    profile = MachineProfile(
        arch="aarch64",
        firmware=args.firmware,
        image=str(disk),
        cpus=cpus,
        memory="512",
        snapshot=False,
        writable=True,
        pvpanic=True,
        dtb=str(dtb),
        qemu_bin=args.qemu,
        gic_version=2,
        serial_stdin=True,
        extra_qemu_args=list(extra),
    )

    services = NetworkServices()
    accept_conn = None
    host_record = {
        "accept_host_port": accept_host_port,
        "accept_connected": False,
        "stalled_http_requested": False,
        "error": None,
    }
    errors: list[str] = []
    artifacts = {
        "case": case_name,
        "cpus": cpus,
        "expected_irq_mode": spec["expected_irq_mode"],
        "stripped_virtio_irqs": stripped_irqs,
        "dtb": str(dtb),
        "argv": [],
        "run_dir": str(run_dir),
    }

    session = None
    try:
        services.start()
        session = MachineSession(
            profile,
            run_dir=run_dir,
            timeout_s=args.timeout - DRAIN_SECONDS,
        )
        artifacts["argv"] = session.build_command()
        session.start()

        session.wait_for(
            lambda text: (
                parse_product_boot_evidence(text, check_shell_io=False)[0]
                and _has_shell_prompt(text)
            )
        )
        if session.timed_out:
            errors.append("timeout waiting for the product shell prompt")
        else:
            cmd = (
                b"/bin/nettest; echo nettest-exit=$?; "
                b"cat /proc/netstat; echo netstat-done\n"
            )
            _send_paced(session, cmd)

            session.wait_for(
                lambda text: any(
                    ln.strip() == "[NET TEST] accept_ready"
                    for ln in _lines(text)
                )
            )
            if session.timed_out:
                errors.append("timeout waiting for '[NET TEST] accept_ready'")
            else:
                try:
                    accept_conn = services.connect_accept(
                        accept_host_port, timeout=5.0
                    )
                    host_record["accept_connected"] = True
                except Exception as exc:
                    host_record["error"] = f"connect_accept failed: {exc!r}"

                session.wait_for(
                    lambda text: any(
                        ln.strip() == "netstat-done" for ln in _lines(text)
                    )
                )
                if session.timed_out:
                    errors.append("timeout waiting for 'netstat-done'")

        session.observe(DRAIN_SECONDS)
        exited_before_stop = session.returncode is not None
        session.stop()
        exited_before_stop = exited_before_stop or not session.stopped_by_runner
        if exited_before_stop:
            errors.append("QEMU exited before the runner stopped it")

        host_record["stalled_http_requested"] = (
            services.stalled_http_requested.is_set()
        )
        artifacts["host"] = host_record
        artifacts["netstat"] = parse_netstat(session.text)
        artifacts["serial"] = session.text
        errors.extend(validate_run(session.text, case_name, host_record))

        after_digest = _sha256(args.image)
        artifacts["source_sha256"] = after_digest
        if after_digest != source_digest:
            errors.append("the source image was modified during the run")
    finally:
        if accept_conn is not None:
            try:
                accept_conn.close()
            except Exception:
                pass
        if session is not None:
            session.close()
        services.close()
        try:
            disk.unlink()
        except FileNotFoundError:
            pass

    if testchan_log.exists():
        v2_res = TestChanReader(testchan_log).finish()
        for perr in v2_res.errors:
            errors.append(f"testchan v2 {perr.kind}: {perr.detail}")
        if v2_res.failure_class:
            errors.append(f"testchan v2 failure_class={v2_res.failure_class}")
    return errors, artifacts


def _resolve_log_root(args) -> Path:
    if args.log_dir:
        return Path(args.log_dir)
    if args.build_dir:
        return Path(args.build_dir) / "logs" / f"{SUITE}-{args.case}"
    raise SystemExit("either --log-dir or --build-dir must be provided")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qemu", required=True)
    parser.add_argument("--firmware", required=True)
    parser.add_argument("--image", required=True)
    parser.add_argument("--log-dir", default="")
    parser.add_argument("--build-dir", default="")
    parser.add_argument("--profile", default="")
    parser.add_argument(
        "--case",
        choices=("all",) + tuple(CASES.keys()),
        default="all",
    )
    parser.add_argument(
        "--timeout",
        type=float,
        default=DEFAULT_TIMEOUT_SECONDS,
    )
    args = parser.parse_args()

    log_root = _resolve_log_root(args)
    log_root.mkdir(parents=True, exist_ok=True)
    source_digest = _sha256(args.image)

    selected = list(CASES.keys()) if args.case == "all" else [args.case]
    overall = 0
    summary = {}
    for case_name in selected:
        errors, artifacts = run_case(case_name, args, log_root, source_digest)
        summary[case_name] = {
            "errors": errors,
            "cpus": artifacts["cpus"],
            "expected_irq_mode": artifacts["expected_irq_mode"],
            "stripped_virtio_irqs": artifacts["stripped_virtio_irqs"],
            "dtb": artifacts["dtb"],
            "argv": artifacts["argv"],
            "host": artifacts.get("host"),
            "netstat": artifacts.get("netstat"),
        }
        (log_root / f"case-{case_name}" / "serial.log").write_text(
            artifacts.get("serial", ""), encoding="utf-8"
        )
        if errors:
            overall = 1
            for err in errors:
                print(f"FAIL: case={case_name}: {err}", file=sys.stderr)
        else:
            ns = artifacts.get("netstat", {})
            eth0 = ns.get("devs", {}).get("eth0", {})
            print(
                f"PASS: case={case_name} "
                f"(irq_mode={eth0.get('irq_mode')} "
                f"irq_count={eth0.get('irq_count')} "
                f"irq_wakes={ns.get('irq_wakes')} "
                f"irq_rx={ns.get('irq_rx_frames')} "
                f"timer_wakes={ns.get('timer_wakes')} "
                f"timer_rx={ns.get('timer_rx_frames')})"
            )

    (log_root / "summary.json").write_text(
        json.dumps(summary, indent=2, sort_keys=True), encoding="utf-8"
    )
    return overall


if __name__ == "__main__":
    raise SystemExit(main())
