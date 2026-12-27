#!/usr/bin/env python3
"""Dual-architecture CURL-5/CURL-6 TLS/HTTPS acceptance runner.

Boots the regular base image (which carries /bin/curl and the default CA
bundle from the package sets), injects the CURL-5 minimal mbedTLS probe
and test CA files into a private scratch copy, and drives the guest shell
over the serial console against the host TLS 1.2/HTTP fixture.
"""

from __future__ import annotations

import argparse
import hashlib
import itertools
import json
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from typing import Callable

_ROOT = Path(__file__).resolve().parents[1]
_STEP_COUNTER = itertools.count(1)
if str(_ROOT) not in sys.path:
    sys.path.insert(0, str(_ROOT))

from qemutests.aarch64_uefi_smp import generate_diagnostic_dtb  # noqa: E402
from qemutests.boot_suite import file_sha256, write_suite_report  # noqa: E402
from qemutests.curl_tls_service import (  # noqa: E402
    HTTP_PAYLOAD,
    HTTPS_PAYLOAD,
    CurlTlsFixtures,
)
from qemutests.harness.disk_inspect import (  # noqa: E402
    extract_ext2_partition,
    find_e2fsprogs_tool,
    splice_ext2_partition,
)
from qemutests.harness.machine import MachineProfile, MachineSession  # noqa: E402
from qemutests.harness.result import RunArchive  # noqa: E402

SUITE_ID = "curl-tls"
PROFILE_TO_ARCH = {
    "x86_64-clang": "x86_64",
    "aarch64-clang": "aarch64",
}
SUITE_BY_ARCH = {
    "x86_64": "curl-tls-x86_64",
    "aarch64": "curl-tls-aarch64",
}
DEFAULT_TIMEOUT_SECONDS = 180.0
POLL_INTERVAL = 0.1
RTC_TOLERANCE_SECONDS = 300
EXPECTED_CIPHER = "TLS-ECDHE-RSA-WITH-AES-128-GCM-SHA256"

STEP_IDS = (
    "version",
    "http_payload",
    "http_redirect",
    "http_refused",
    "https_default",
    "https_cacert",
    "https_unknown_ca",
    "https_hostname_mismatch",
    "https_expired",
    "probe_trusted",
    "probe_cacert",
    "probe_unknown_ca",
    "probe_hostname_mismatch",
)

_EXPECTED_REQUESTS = {
    "http": ["/payload", "/redirect", "/payload"],
    "trusted": ["/payload", "/payload"],
    "cacert": ["/payload", "/payload"],
    "unknown_ca": [],
    "hostname_mismatch": [],
    "expired": [],
}

_MBEDTLS_BADCERT_EXPIRED = 0x01
_MBEDTLS_BADCERT_CN_MISMATCH = 0x04
_MBEDTLS_BADCERT_NOT_TRUSTED = 0x08


def _debugfs(slice_path: Path, *requests: str, check: bool = True) -> subprocess.CompletedProcess:
    debugfs = find_e2fsprogs_tool("debugfs")
    cmd = [debugfs, "-w", *requests, str(slice_path)]
    result = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    if check and result.returncode != 0:
        raise RuntimeError(
            f"debugfs {' '.join(requests)} failed rc={result.returncode}: "
            f"{(result.stderr or result.stdout).strip()}"
        )
    return result


def inject_ext2_files(
    slice_path: str | Path,
    files: dict[str, tuple[bytes, int]],
    append: dict[str, bytes] | None = None,
) -> None:
    """Inject files (and optionally append to existing files) in an ext2 image."""
    slice_path = Path(slice_path)
    with tempfile.TemporaryDirectory(prefix="os01-inject-") as td:
        td_path = Path(td)
        dirs_created: set[str] = set()
        for guest_path in list(files) + list((append or {}).keys()):
            parts = Path(guest_path).parts
            current = ""
            for part in parts[1:-1]:
                current = f"{current}/{part}"
                if current in dirs_created:
                    continue
                dirs_created.add(current)
                _debugfs(slice_path, "-R", f"mkdir {current}", check=False)
        for index, (guest_path, (content, mode)) in enumerate(files.items()):
            host_path = td_path / f"inject-{index}"
            host_path.write_bytes(content)
            _debugfs(slice_path, "-R", f"rm {guest_path}", check=False)
            _debugfs(slice_path, "-R", f"write {host_path} {guest_path}")
            _debugfs(
                slice_path,
                "-R",
                f"sif {guest_path} mode 0{0o100000 | mode:o}",
            )
        for index, (guest_path, extra) in enumerate((append or {}).items()):
            old_host = td_path / f"old-{index}"
            _debugfs(
                slice_path,
                "-R",
                f"dump {guest_path} {old_host}",
                check=False,
            )
            old = old_host.read_bytes() if old_host.exists() else b""
            combined = old + (b"\n" if old and not old.endswith(b"\n") else b"") + extra
            new_host = td_path / f"new-{index}"
            new_host.write_bytes(combined)
            _debugfs(slice_path, "-R", f"rm {guest_path}", check=False)
            _debugfs(slice_path, "-R", f"write {new_host} {guest_path}")
            _debugfs(slice_path, "-R", f"sif {guest_path} mode 0100644")


def inject_image_files(
    base_image: str | Path,
    out_image: str | Path,
    files: dict[str, tuple[bytes, int]],
    append: dict[str, bytes] | None = None,
) -> None:
    """Clone base_image into out_image and inject files into its ext2 partition."""
    base = Path(base_image)
    out = Path(out_image)
    out.parent.mkdir(parents=True, exist_ok=True)
    result = subprocess.run(
        ["cp", "--reflink=auto", str(base), str(out)],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    if result.returncode != 0:
        shutil.copy2(base, out)
    with tempfile.TemporaryDirectory(prefix="os01-inject-img-") as td:
        slice_path = Path(td) / "rootfs.ext2"
        _, offset, _ = extract_ext2_partition(out, slice_path)
        inject_ext2_files(slice_path, files, append=append)
        splice_ext2_partition(out, slice_path, offset)


def prepare_tls_image(
    base_image: str | Path,
    out_image: str | Path,
    *,
    probe_elf: str | Path,
    pki: object,
) -> None:
    """Inject the CURL-5 probe, test CAs, and default-bundle trust into an image."""
    probe_bytes = Path(probe_elf).read_bytes()
    inject_image_files(
        base_image,
        out_image,
        {
            "/bin/test_curl_tls": (probe_bytes, 0o755),
            "/etc/curl-test/ca1.pem": (Path(pki.ca1_pem).read_bytes(), 0o644),
            "/etc/curl-test/ca2.pem": (Path(pki.ca2_pem).read_bytes(), 0o644),
        },
        append={
            "/etc/ssl/certs/ca-certificates.crt": Path(pki.ca1_pem).read_bytes()
        },
    )


def validate_version(text: str, arch: str) -> list[str]:
    errors: list[str] = []
    if "curl 8.24.0" not in text:
        errors.append(f"version: missing curl 8.24.0: {text!r}")
    if f"({arch}-unknown-linux-gnu)" not in text:
        errors.append(f"version: missing target arch {arch}: {text!r}")
    if "libcurl/8.24.0" not in text:
        errors.append(f"version: missing libcurl/8.24.0: {text!r}")
    if not re.search(r"mbedTLS/\d+\.\d+\.\d+", text):
        errors.append(f"version: missing mbedTLS backend: {text!r}")
    protocols = re.search(r"(?m)^Protocols:[ \t]+(.*)$", text)
    if protocols is None:
        errors.append(f"version: missing Protocols line: {text!r}")
    else:
        tokens = set(protocols.group(1).split())
        for proto in ("http", "https"):
            if proto not in tokens:
                errors.append(f"version: Protocols missing {proto}: {protocols.group(1)!r}")
    features = re.search(r"(?m)^Features:[ \t]+(.*)$", text)
    if features is None:
        errors.append(f"version: missing Features line: {text!r}")
    else:
        tokens = set(features.group(1).split())
        if "SSL" not in tokens:
            errors.append(f"version: Features missing SSL: {features.group(1)!r}")
    return errors


def _parse_probe_fields(output: str) -> dict[str, str]:
    fields: dict[str, str] = {}
    for line in output.splitlines():
        stripped = line.strip()
        if not (stripped.startswith("PASS ") or stripped.startswith("FAIL ")):
            continue
        for token in stripped.split()[1:]:
            if "=" in token:
                key, value = token.split("=", 1)
                fields[key] = value
    return fields


def _parse_flags(value: str) -> int | None:
    try:
        return int(value, 16) if value.lower().startswith("0x") else int(value, 0)
    except ValueError:
        return None


def validate_evidence(
    steps: dict[str, tuple[int, str]],
    requests: dict[str, list[str]],
    *,
    host_now: float,
    arch: str,
) -> list[str]:
    errors: list[str] = []
    missing = [step for step in STEP_IDS if step not in steps]
    for step in missing:
        errors.append(f"missing step result: {step}")

    def step_data(name: str) -> tuple[int, str] | None:
        return steps.get(name)

    data = step_data("version")
    if data is not None:
        rc, out = data
        if rc != 0:
            errors.append(f"version: rc={rc} output={out!r}")
        else:
            errors.extend(validate_version(out, arch))

    for name in ("http_payload", "http_redirect"):
        data = step_data(name)
        if data is not None:
            rc, out = data
            if rc != 0:
                errors.append(f"{name}: rc={rc} output={out!r}")
            elif HTTP_PAYLOAD.decode().strip() not in out:
                errors.append(f"{name}: missing HTTP payload output: {out!r}")

    data = step_data("http_refused")
    if data is not None:
        rc, out = data
        if rc != 7:
            errors.append(f"http_refused: expected curl rc=7, got rc={rc} output={out!r}")
        elif "Failed to connect" not in out and "curl: (7)" not in out:
            errors.append(f"http_refused: missing connect-failure message: {out!r}")

    for name in ("https_default", "https_cacert"):
        data = step_data(name)
        if data is not None:
            rc, out = data
            if rc != 0:
                errors.append(f"{name}: rc={rc} output={out!r}")
            elif HTTPS_PAYLOAD.decode().strip() not in out:
                errors.append(f"{name}: missing HTTPS payload output: {out!r}")

    negative_curl = {
        "https_unknown_ca": (
            "not correctly signed by the trusted CA",
            "not trusted",
        ),
        "https_hostname_mismatch": (
            "Common Name",
            "does not match",
            "does not match the expected CN",
        ),
        "https_expired": (
            "validity has expired",
            "expired",
        ),
    }
    for name, needles in negative_curl.items():
        data = step_data(name)
        if data is not None:
            rc, out = data
            if rc != 60:
                errors.append(f"{name}: expected curl rc=60, got rc={rc} output={out!r}")
            elif not any(needle in out for needle in needles):
                errors.append(f"{name}: missing certificate failure message: {out!r}")

    rtc_values: list[tuple[str, int]] = []
    for name in ("probe_trusted", "probe_cacert"):
        data = step_data(name)
        if data is None:
            continue
        rc, out = data
        if rc != 0:
            errors.append(f"{name}: probe rc={rc} output={out!r}")
            continue
        if "PASS " not in out:
            errors.append(f"{name}: missing PASS line: {out!r}")
        fields = _parse_probe_fields(out)
        if fields.get("psa") != "0":
            errors.append(f"{name}: PSA init failed: psa={fields.get('psa')!r} output={out!r}")
        try:
            ca_count = int(fields.get("ca", "0"))
        except ValueError:
            ca_count = 0
        if ca_count < 1:
            errors.append(f"{name}: CA file did not yield a certificate: ca={fields.get('ca')!r}")
        cipher = fields.get("cipher", "")
        if not cipher.startswith("TLS-"):
            errors.append(f"{name}: missing TLS cipher evidence: {out!r}")
        if cipher and cipher != EXPECTED_CIPHER:
            errors.append(f"{name}: unexpected cipher {cipher!r}")
        try:
            rtc_values.append((name, int(fields["rtc"])))
        except (KeyError, ValueError):
            errors.append(f"{name}: missing/invalid rtc evidence: {out!r}")

    for name, expected_flag, forbidden_flag in (
        ("probe_unknown_ca", _MBEDTLS_BADCERT_NOT_TRUSTED, _MBEDTLS_BADCERT_CN_MISMATCH),
        ("probe_hostname_mismatch", _MBEDTLS_BADCERT_CN_MISMATCH, _MBEDTLS_BADCERT_NOT_TRUSTED),
    ):
        data = step_data(name)
        if data is None:
            continue
        rc, out = data
        if rc != 1:
            errors.append(f"{name}: expected probe rc=1, got rc={rc} output={out!r}")
            continue
        if "FAIL handshake" not in out:
            errors.append(f"{name}: missing FAIL handshake line: {out!r}")
        fields = _parse_probe_fields(out)
        flags = _parse_flags(fields.get("flags", ""))
        if flags is None:
            errors.append(f"{name}: missing/invalid flags: {out!r}")
        else:
            if not (flags & expected_flag):
                errors.append(
                    f"{name}: expected verify flag 0x{expected_flag:08X}, got 0x{flags:08X}"
                )
            if flags & forbidden_flag:
                errors.append(
                    f"{name}: unexpected verify flag 0x{forbidden_flag:08X} in 0x{flags:08X}"
                )

    for name, rtc in rtc_values:
        if abs(rtc - int(host_now)) > RTC_TOLERANCE_SECONDS:
            errors.append(
                f"{name}: rtc={rtc} outside {RTC_TOLERANCE_SECONDS}s of host {int(host_now)}"
            )

    for name, expected in _EXPECTED_REQUESTS.items():
        actual = list(requests.get(name, []))
        if actual != expected:
            errors.append(
                f"host requests for {name}: expected {expected!r}, got {actual!r}"
            )
    return errors


def _run_step(
    session: MachineSession, step_id: str, command: str, timeout: float
) -> tuple[int | None, str]:
    nonce = next(_STEP_COUNTER)
    begin = f"__B{nonce}__"
    end_prefix = f"__E{nonce}__"
    payload = (
        f"printf '%s\\n' '{begin}'; {command}; "
        f"printf '{end_prefix}%s\\n' \"$?\"\n"
    )
    session.send(payload.encode("utf-8"))
    begin_re = re.compile(rf"(?:^|\n){re.escape(begin)}\r?(?:\n|$)")
    end_re = re.compile(rf"(?:^|\n){re.escape(end_prefix)}(-?\d+)\r?(?:\n|$)")
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        text = session.text
        matches = list(begin_re.finditer(text))
        if matches:
            tail = text[matches[-1].end():]
            end = end_re.search(tail)
            if end is not None:
                body = tail[:end.start()]
                body = body.replace("\r\n", "\n").replace("\r", "\n")
                return int(end.group(1)), body.strip("\n")
        if session.returncode is not None:
            break
        time.sleep(0.05)
    return None, ""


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


def _build_steps(ports: dict[str, int], refused_port: int) -> list[tuple[str, str]]:
    return [
        ("version", "/bin/curl --version"),
        ("http_payload", f"/bin/curl -sS http://10.0.2.2:{ports['http']}/payload"),
        ("http_redirect", f"/bin/curl -sS -L http://10.0.2.2:{ports['http']}/redirect"),
        ("http_refused", f"/bin/curl -sS --connect-timeout 2 http://10.0.2.2:{refused_port}/ 2>&1"),
        (
            "https_default",
            f"/bin/curl -sS --resolve web.os01.test:{ports['trusted']}:10.0.2.2 "
            f"https://web.os01.test:{ports['trusted']}/payload",
        ),
        (
            "https_cacert",
            f"/bin/curl -sS --cacert /etc/curl-test/ca2.pem "
            f"--resolve web2.os01.test:{ports['cacert']}:10.0.2.2 "
            f"https://web2.os01.test:{ports['cacert']}/payload",
        ),
        (
            "https_unknown_ca",
            f"/bin/curl -sS --resolve web2.os01.test:{ports['unknown_ca']}:10.0.2.2 "
            f"https://web2.os01.test:{ports['unknown_ca']}/payload 2>&1",
        ),
        (
            "https_hostname_mismatch",
            f"/bin/curl -sS --resolve other.os01.test:{ports['hostname_mismatch']}:10.0.2.2 "
            f"https://other.os01.test:{ports['hostname_mismatch']}/payload 2>&1",
        ),
        (
            "https_expired",
            f"/bin/curl -sS --resolve expired.os01.test:{ports['expired']}:10.0.2.2 "
            f"https://expired.os01.test:{ports['expired']}/payload 2>&1",
        ),
        (
            "probe_trusted",
            f"/bin/test_curl_tls 10.0.2.2 {ports['trusted']} "
            "/etc/curl-test/ca1.pem web.os01.test",
        ),
        (
            "probe_cacert",
            f"/bin/test_curl_tls 10.0.2.2 {ports['cacert']} "
            "/etc/curl-test/ca2.pem web2.os01.test",
        ),
        (
            "probe_unknown_ca",
            f"/bin/test_curl_tls 10.0.2.2 {ports['unknown_ca']} "
            "/etc/curl-test/ca1.pem web2.os01.test",
        ),
        (
            "probe_hostname_mismatch",
            f"/bin/test_curl_tls 10.0.2.2 {ports['hostname_mismatch']} "
            "/etc/curl-test/ca1.pem other.os01.test",
        ),
    ]


def run(
    args: argparse.Namespace,
    *,
    session_factory: Callable[..., MachineSession] = MachineSession,
    fixtures_factory: Callable[[Path], CurlTlsFixtures] = CurlTlsFixtures,
) -> int:
    started = time.monotonic()
    arch = args.arch
    profile = args.profile
    expected_arch = PROFILE_TO_ARCH.get(profile)
    if expected_arch is None or expected_arch != arch or arch not in SUITE_BY_ARCH:
        print(
            f"[curl-tls-e2e] ERROR: profile {profile!r} does not match arch {arch!r}",
            file=sys.stderr,
        )
        return 1
    suite = SUITE_BY_ARCH[arch]
    timeout = float(getattr(args, "timeout", DEFAULT_TIMEOUT_SECONDS) or DEFAULT_TIMEOUT_SECONDS)
    try:
        archive = RunArchive.create(Path(args.build_dir), suite)
    except Exception as exc:  # noqa: BLE001
        print(f"[curl-tls-e2e] ERROR: failed to create run archive: {exc}", file=sys.stderr)
        return 1

    errors: list[str] = []
    steps: dict[str, tuple[int, str]] = {}
    image_sha_before = file_sha256(args.image)
    image_sha_after = None
    if image_sha_before is None:
        errors.append(f"source image missing or unreadable: {args.image}")

    probe_path = Path(args.build_dir) / "artifacts" / "user" / "test_curl_tls.elf"
    if not probe_path.is_file():
        errors.append(f"CURL-5 TLS probe binary missing: {probe_path}")

    fixtures: CurlTlsFixtures | None = None
    session: MachineSession | None = None
    host_now = time.time()
    try:
        if not errors:
            fixtures = fixtures_factory(archive.run_dir / "curl-tls-fixtures")
            ports = fixtures.start()
            scratch = archive.run_dir / "scratch.img"
            prepare_tls_image(
                args.image, scratch, probe_elf=probe_path, pki=fixtures.pki
            )
            net_args: list[str]
            firmware = args.firmware
            dtb = None
            machine = None
            if arch == "x86_64":
                net_args = [
                    "-device",
                    "e1000,netdev=net0",
                    "-netdev",
                    "user,id=net0,dhcpstart=10.0.2.20",
                ]
                machine = "q35"
            else:
                firmware = _prepare_aarch64_firmware(args.firmware, archive.run_dir)
                net_args = [
                    "-global",
                    "virtio-mmio.force-legacy=off",
                    "-device",
                    "virtio-net-device,netdev=net0",
                    "-netdev",
                    "user,id=net0,dhcpstart=10.0.2.20",
                ]
                dtb = generate_diagnostic_dtb(
                    args.qemu,
                    str(archive.run_dir),
                    1,
                    ram_mib=512,
                    gic_version=2,
                    extra_qemu_args=net_args,
                )
            profile_args = MachineProfile(
                arch=arch,
                firmware=firmware,
                image=str(scratch),
                cpus=1,
                memory="512",
                snapshot=False,
                writable=True,
                pvpanic=True,
                no_shutdown=True,
                modern_virtio_mmio=(arch == "aarch64"),
                gic_version=2,
                dtb=dtb,
                qemu_bin=args.qemu,
                machine=machine,
                serial_stdin=True,
                extra_qemu_args=net_args,
            )
            session = session_factory(profile_args, run_dir=archive.run_dir)
            session.start()
            boot_deadline = started + timeout
            session.wait_for(
                lambda text: "# " in text,
                timeout=max(1.0, min(60.0, boot_deadline - time.monotonic())),
            )
            if session.timed_out or "# " not in session.text:
                errors.append("timed out waiting for guest shell prompt")
            else:
                session.observe(3.0)
                ready_rc, ready_out = _run_step(
                    session,
                    "net_ready",
                    f"t=0; while ! /bin/curl -sS -m1 "
                    f"http://10.0.2.2:{ports['ready']}/health >/dev/null 2>&1; "
                    f"do t=$((t+1)); [ $t -gt 25 ] && exit 1; sleep 1; done",
                    timeout=45.0,
                )
                if ready_rc != 0:
                    errors.append(f"net_ready failed rc={ready_rc} output={ready_out!r}")
                else:
                    for step_id, command in _build_steps(ports, fixtures.refused_port):
                        rc, output = _run_step(session, step_id, command, timeout=30.0)
                        if rc is None:
                            errors.append(f"step {step_id} timed out")
                            break
                        steps[step_id] = (rc, output)
                    host_now = time.time()
            if session.returncode is not None:
                errors.append(f"QEMU exited before runner stop (rc={session.returncode})")
    except Exception as exc:  # noqa: BLE001
        errors.append(f"runner error: {exc!r}")
    finally:
        if session is not None:
            try:
                session.stop()
            except Exception as exc:  # noqa: BLE001
                errors.append(f"session stop failed: {exc!r}")
        if fixtures is not None:
            try:
                fixtures.close()
            except Exception as exc:  # noqa: BLE001
                errors.append(f"fixture close failed: {exc!r}")

    if not errors and fixtures is not None:
        errors.extend(
            validate_evidence(
                steps,
                fixtures.requests,
                host_now=host_now,
                arch=arch,
            )
        )
        if fixtures.errors:
            errors.extend(f"fixture error: {e}" for e in fixtures.errors)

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

    evidence = {
        "suite": suite,
        "profile": profile,
        "arch": arch,
        "steps": {
            step: {"rc": rc, "output": out}
            for step, (rc, out) in steps.items()
        },
        "ports": dict(getattr(fixtures, "ports", {}) or {}),
        "requests": {
            name: list(paths)
            for name, paths in (getattr(fixtures, "requests", {}) or {}).items()
        },
        "errors": list(errors),
        "image_sha256_before": image_sha_before,
        "image_sha256_after": image_sha_after,
    }
    try:
        (archive.run_dir / "curl-tls.json").write_text(
            json.dumps(evidence, indent=2) + "\n", encoding="utf-8"
        )
    except OSError as exc:
        errors.append(f"failed to write curl-tls.json: {exc}")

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
        failure_class=None if ok else "curl_tls_e2e_fail",
        proto_version=2,
    )
    if not report_ok:
        print("[curl-tls-e2e] ERROR: failed to write result.json", file=sys.stderr)
        return 1
    if ok:
        print(f"[curl-tls-e2e:{arch}] PASS: {suite}")
        return 0
    for err in errors:
        print(f"[curl-tls-e2e:{arch}] FAIL: {err}", file=sys.stderr)
    return 1


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--profile", required=True)
    parser.add_argument("--arch", required=True, choices=sorted(SUITE_BY_ARCH))
    parser.add_argument("--qemu", required=True)
    parser.add_argument("--firmware", required=True)
    parser.add_argument("--image", required=True)
    parser.add_argument("--build-dir", required=True)
    parser.add_argument("--timeout", type=float, default=DEFAULT_TIMEOUT_SECONDS)
    args = parser.parse_args(argv)
    args.argv = argv if argv is not None else sys.argv
    return run(args)


if __name__ == "__main__":
    sys.exit(main())
