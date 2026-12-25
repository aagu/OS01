#!/usr/bin/env python3
"""AArch64 MMIO network boot + socket fd ABI acceptance runner.

Boots the aarch64 product image twice from private writable copies:

  on   modern virtio-mmio NIC plus a host-side TCP service.  Requires the
       MMIO eth0 registration, the lwIP netif/DHCP evidence, the stack
       online line, the EL0 probe PASS line AND the host-side record of
       the exact request it received and the exact reply it sent.
  off  ``-nic none``.  Requires the no-device stack skip and the probe
       PASS line; any network evidence is a failure.

Timeout, a QEMU that exited before the runner stopped it, a fatal line,
missing or duplicate PASS/exit evidence, a host service failure or a
modified source image all fail the run.
"""

import argparse
import hashlib
import json
import re
import shutil
import socket
import sys
import threading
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
from qemutests.boot_suite import write_suite_report  # noqa: E402
from qemutests.harness.machine import MachineProfile, MachineSession  # noqa: E402
from qemutests.harness.result import RunArchive  # noqa: E402

SUITE = "aarch64-network-boot"
BOOT_DEADLINE_SECONDS = 120.0
DRAIN_SECONDS = 1.5
REQUEST = b"OS01-A64-REQUEST\n"
REPLY = b"OS01-A64-REPLY\n"

NET_QEMU_ARGS = (
    "-global", "virtio-mmio.force-legacy=off",
    "-device", "virtio-net-device,netdev=net0",
    "-netdev", "user,id=net0,dhcpstart=10.0.2.20",
)
NO_NIC_QEMU_ARGS = ("-nic", "none")

FATAL_RE = re.compile(
    r"(\bFATAL\b|\bPANIC\b|\bOops\b|kernel panic|aarch64-net-boot: FAIL)",
    re.I,
)
MMIO_ETH0_RE = re.compile(r"virtio-net-mmio: eth0 @")
IRQ_MODE_RE = re.compile(r"\birq_mode=")


def _lines(text):
    return [line.rstrip("\r") for line in text.splitlines()]


def _first(lines, predicate):
    for index, line in enumerate(lines):
        if predicate(line):
            return index
    return None


def _require(errors, lines, description, predicate):
    index = _first(lines, predicate)
    if index is None:
        errors.append(f"missing {description}")
    return index


def validate_serial(text: str, mode: str) -> list[str]:
    """Serial-only verdict for one mode; host evidence is checked separately."""
    errors: list[str] = []
    lines = _lines(text)

    for line in lines:
        if FATAL_RE.search(line):
            errors.append(f"fatal/fail line observed: {line.strip()}")

    ok, boot_errors = parse_product_boot_evidence(text, check_shell_io=False)
    if not ok:
        errors.extend(boot_errors)

    pass_marker = f"aarch64-net-boot: PASS mode={mode}"
    pass_hits = [line for line in lines if line.strip() == pass_marker]
    if not pass_hits:
        errors.append(f"missing standalone '{pass_marker}' line")
    elif len(pass_hits) > 1:
        errors.append(f"duplicate '{pass_marker}' line ({len(pass_hits)})")

    other = "off" if mode == "on" else "on"
    if any(line.strip() == f"aarch64-net-boot: PASS mode={other}" for line in lines):
        errors.append(f"unexpected PASS line for mode={other}")

    exit_hits = [line.strip() for line in lines
                 if line.strip().startswith("aarch64-net-boot-exit=")]
    if "aarch64-net-boot-exit=0" not in exit_hits:
        errors.append("missing 'aarch64-net-boot-exit=0' marker")
    bad_exits = [hit for hit in exit_hits if hit != "aarch64-net-boot-exit=0"]
    if bad_exits:
        errors.append(f"non-zero probe exit observed: {bad_exits[0]}")
    if len(exit_hits) > 1:
        errors.append(f"duplicate probe exit marker ({len(exit_hits)})")

    if mode == "on":
        pid1 = _require(errors, lines, "PID 1 creation marker",
                         lambda line: "init-created pid=1" in line)
        mmio = _require(
            errors, lines,
            "MMIO eth0 driver line with irq_mode=",
            lambda line: MMIO_ETH0_RE.search(line) and IRQ_MODE_RE.search(line),
        )
        registered = _require(errors, lines, "net: registered eth0",
                               lambda line: line.strip().startswith("net: registered eth0"))
        netif_up = _require(errors, lines, "net: eth0 netif up",
                            lambda line: line.strip() == "net: eth0 netif up")
        dhcp = _require(errors, lines, "net: eth0 dhcp_start rc=0",
                        lambda line: line.strip() == "net: eth0 dhcp_start rc=0")
        online = _require(
            errors, lines, "net: stack online with 1 active adapter(s)",
            lambda line: line.strip() == "net: stack online with 1 active adapter(s)",
        )

        for line in lines:
            stripped = line.strip()
            if (stripped.startswith("net: eth0 dhcp_start rc=")
                    and stripped != "net: eth0 dhcp_start rc=0"):
                errors.append(f"non-zero DHCP result observed: {stripped}")
            if stripped == "net: no network devices registered, skipping stack start":
                errors.append("no-device stack skip observed in on mode")

        def order(before, after, description):
            if before is None or after is None:
                return
            if before >= after:
                errors.append(description)

        order(registered, netif_up, "eth0 registration must precede the netif bring-up")
        order(mmio, netif_up, "MMIO driver line must precede the netif bring-up")
        order(pid1, netif_up, "PID 1 creation must precede the netif bring-up")
        order(netif_up, dhcp, "netif bring-up must precede dhcp_start()")
        order(dhcp, online, "dhcp_start() must precede the stack online line")
    else:
        _require(
            errors, lines,
            "net: no network devices registered, skipping stack start",
            lambda line: line.strip() == "net: no network devices registered, skipping stack start",
        )
        offenders = []
        for line in lines:
            stripped = line.strip()
            if (MMIO_ETH0_RE.search(stripped)
                    or stripped.startswith("net: registered eth0")
                    or stripped.startswith("net: stack online")
                    or stripped.endswith(" netif up")
                    or " dhcp_start rc=" in stripped):
                offenders.append(stripped)
        if offenders:
            errors.append(f"unexpected network evidence in off mode: {offenders[0]}")

    return errors


def validate_host_exchange(record, mode: str) -> list[str]:
    """Host-side TCP record; on mode cannot pass without it."""
    errors: list[str] = []
    if mode != "on":
        return errors
    if record is None:
        errors.append("missing host TCP exchange record")
        return errors
    if record.get("error"):
        errors.append(f"host service failure: {record['error']}")
    if not record.get("accepted"):
        errors.append("host service never accepted a connection")
    received = record.get("received", "")
    sent = record.get("sent", "")
    if received != REQUEST.decode("ascii"):
        errors.append(f"host received {received!r}, expected {REQUEST.decode('ascii')!r}")
    if sent != REPLY.decode("ascii"):
        errors.append(f"host sent {sent!r}, expected {REPLY.decode('ascii')!r}")
    return errors


def validate_run(serial_text: str, mode: str, host=None) -> list[str]:
    errors = list(validate_serial(serial_text, mode))
    errors.extend(validate_host_exchange(host, mode))
    return errors


class HostService:
    """Loopback TCP service: replies only after the full fixed request."""

    def __init__(self):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.listen(1)
        self.port = self.sock.getsockname()[1]
        self.accepted = False
        self.received = b""
        self.sent = b""
        self.guest_closed = False
        self.error = None
        self._thread = None

    def start(self):
        self._thread = threading.Thread(target=self._serve, daemon=True)
        self._thread.start()

    def _serve(self):
        conn = None
        try:
            self.sock.settimeout(60.0)
            conn, _ = self.sock.accept()
            self.accepted = True
            conn.settimeout(30.0)
            deadline = time.monotonic() + 60.0
            while len(self.received) < len(REQUEST) and time.monotonic() < deadline:
                chunk = conn.recv(64)
                if not chunk:
                    break
                self.received += chunk
            if self.received == REQUEST:
                # Two segments so the guest actively sees a split reply.
                conn.sendall(REPLY[:3])
                time.sleep(0.05)
                conn.sendall(REPLY[3:])
                self.sent = REPLY
            try:
                while True:
                    if not conn.recv(64):
                        self.guest_closed = True
                        break
            except socket.timeout:
                pass
        except Exception as exc:  # pragma: no cover - environment failure
            self.error = repr(exc)
        finally:
            if conn is not None:
                try:
                    conn.close()
                except Exception:
                    pass

    def record(self):
        return {
            "port": self.port,
            "accepted": self.accepted,
            "received": self.received.decode("ascii", "replace"),
            "sent": self.sent.decode("ascii", "replace"),
            "guest_closed": self.guest_closed,
            "error": self.error,
        }

    def close(self):
        try:
            self.sock.close()
        except Exception:
            pass
        if self._thread is not None:
            self._thread.join(timeout=5.0)


def _sha256(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def run_mode(mode, args, log_root, source_digest):
    """Boot one mode; returns (errors, artifacts)."""
    run_dir = Path(log_root) / f"mode-{mode}"
    run_dir.mkdir(parents=True, exist_ok=True)
    disk = run_dir / "disk.img"
    shutil.copyfile(args.image, disk)

    extra = NET_QEMU_ARGS if mode == "on" else NO_NIC_QEMU_ARGS
    dtb = generate_diagnostic_dtb(
        args.qemu, str(run_dir), 1, ram_mib=512, gic_version=2,
        extra_qemu_args=extra,
    )
    argv = qemu_command(
        args.qemu, 1, str(disk), args.firmware, dtb,
        writable=True, gic_version=2,
    ) + list(extra)

    started = time.monotonic()
    service = HostService() if mode == "on" else None
    errors: list[str] = []
    artifacts = {"mode": mode, "dtb": str(dtb), "argv": argv, "run_dir": str(run_dir)}
    session = None
    try:
        if service is not None:
            service.start()
        prof = MachineProfile(
            arch="aarch64",
            firmware=str(args.firmware),
            image=str(disk),
            cpus=1,
            memory=512,
            writable=True,
            serial_stdin=True,
            gic_version=2,
            qemu_bin=args.qemu,
        )
        session = MachineSession(
            prof, run_dir=run_dir,
            timeout_s=BOOT_DEADLINE_SECONDS - DRAIN_SECONDS,
            argv_override=argv,
        )
        session.start()
        session.wait_for(
            lambda text: parse_product_boot_evidence(text, check_shell_io=False)[0]
        )
        if session.timed_out:
            errors.append("timeout waiting for the product shell")
        else:
            probe_args = "off" if mode == "off" else f"on {service.port}"
            session.send(
                f"/bin/aarch64_net_boot_probe {probe_args}; "
                "echo aarch64-net-boot-exit=$?\n".encode()
            )
            session.wait_for(
                lambda text: any(
                    line.strip().startswith("aarch64-net-boot-exit=")
                    for line in text.splitlines()
                )
            )
            if session.timed_out:
                errors.append("timeout waiting for the probe exit marker")
        session.observe(DRAIN_SECONDS)
        exited_before_stop = session.returncode is not None
        session.stop()
        exited_before_stop = exited_before_stop or not session.stopped_by_runner
        if exited_before_stop:
            errors.append("QEMU exited before the runner stopped it")

        host_record = service.record() if service is not None else None
        artifacts["host"] = host_record
        errors.extend(validate_run(session.text, mode, host_record))
        artifacts["serial"] = session.text

        after_digest = _sha256(args.image)
        artifacts["source_sha256"] = after_digest
        if after_digest != source_digest:
            errors.append("the source image was modified during the run")
    finally:
        if session is not None:
            session.close()
        if service is not None:
            service.close()
        try:
            disk.unlink()
        except FileNotFoundError:
            pass

    write_suite_report(
        RunArchive(run_dir),
        suite=f"{SUITE}-{mode}",
        argv=argv,
        profile=getattr(args, "profile", "aarch64-clang"),
        session=session,
        started_monotonic=started,
        status="TIMEOUT" if (session is not None and session.timed_out) else ("PASS" if not errors else "FAIL"),
        runner_exit_code=0 if not errors else 1,
        errors=errors,
        cpu=1,
        memory_mib=512,
        firmware=args.firmware,
        image=args.image,
        extra={"mode": mode, "dtb": str(dtb)},
    )
    return errors, artifacts


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qemu", required=True)
    parser.add_argument("--firmware", required=True)
    parser.add_argument("--image", required=True)
    parser.add_argument("--log-dir", required=True)
    args = parser.parse_args()

    log_root = Path(args.log_dir)
    log_root.mkdir(parents=True, exist_ok=True)
    source_digest = _sha256(args.image)

    overall = 0
    summary = {}
    for mode in ("on", "off"):
        errors, artifacts = run_mode(mode, args, log_root, source_digest)
        summary[mode] = {"errors": errors, "dtb": artifacts["dtb"],
                         "argv": artifacts["argv"], "host": artifacts.get("host")}
        (log_root / f"mode-{mode}" / "serial.log").write_text(
            artifacts.get("serial", ""), encoding="utf-8")
        if errors:
            overall = 1
            for err in errors:
                print(f"FAIL: mode={mode}: {err}", file=sys.stderr)
        else:
            print(f"PASS: mode={mode}")

    (log_root / "summary.json").write_text(
        json.dumps(summary, indent=2, sort_keys=True), encoding="utf-8")
    return overall


if __name__ == "__main__":
    raise SystemExit(main())
