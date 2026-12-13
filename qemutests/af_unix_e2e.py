#!/usr/bin/env python3
"""Dual-arch offline QEMU E2E runner for GUI-5a named AF_UNIX sockets.

Boots an OS01 disk image with no network device (-net none), runs
``/bin/test_af_unix`` from the guest shell, and verifies the standalone
``test_af_unix: PASS`` line with no fatal/panic output.
"""

from __future__ import annotations

import argparse
import re
import sys
import tempfile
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
from qemutests.harness.process import ProcessSession  # noqa: E402
from qemutests.harness.qemu_cmd import build_qemu_x86  # noqa: E402

DEFAULT_TIMEOUT_SECONDS = 120.0
SERIAL_CHUNK_BYTES = 8
SERIAL_CHUNK_DELAY_SECONDS = 0.05

PASS_LINE_RE = re.compile(r"(?:^|\r|\n)test_af_unix: PASS(?:\r?\n|$)")
FAIL_LINE_RE = re.compile(r"(?:^|\r|\n)test_af_unix: FAIL\b")
FATAL_RE = re.compile(r"(\bFATAL\b|\bPANIC\b|\bOops\b|kernel panic)", re.I)
PROMPT_RE = re.compile(r"(built-in shell \(ash\)|[/~] # )", re.M)


def _send_paced(session: ProcessSession, line: str) -> None:
    data = line.encode("utf-8")
    for idx in range(0, len(data), SERIAL_CHUNK_BYTES):
        session.send(data[idx : idx + SERIAL_CHUNK_BYTES])
        time.sleep(SERIAL_CHUNK_DELAY_SECONDS)


def _default_firmware(arch: str) -> str:
    if arch == "aarch64":
        candidates = (
            "/usr/share/qemu-efi-aarch64/QEMU_EFI.fd",
            "/usr/share/AAVMF/AAVMF_CODE.fd",
            "/usr/share/OVMF/aarch64/QEMU_EFI.fd",
        )
    else:
        candidates = (
            "/usr/share/OVMF/OVMF_CODE.fd",
            "/usr/share/OVMF/OVMF_CODE_4M.fd",
            "/usr/share/OVMF/x64/OVMF_CODE.4m.fd",
            "/usr/share/ovmf/OVMF.fd",
        )
    for path in candidates:
        if Path(path).is_file():
            return path
    return candidates[0]


def build_argv(
    *,
    arch: str,
    image: str,
    firmware: str,
    qemu: str | None,
    cpus: int,
    work_dir: Path,
) -> list[str]:
    if arch == "aarch64":
        qemu_bin = qemu or "qemu-system-aarch64"
        fw_path = Path(firmware)
        if fw_path.is_file() and fw_path.stat().st_size < 64 * 1024 * 1024:
            padded = work_dir / "QEMU_EFI.fd"
            padded.write_bytes(fw_path.read_bytes())
            with padded.open("r+b") as fh:
                fh.truncate(64 * 1024 * 1024)
            firmware = str(padded)
        dtb = generate_diagnostic_dtb(
            qemu_bin, str(work_dir), cpus=cpus, gic_version=2
        )
        argv = qemu_command(
            qemu_bin,
            cpus,
            image,
            firmware,
            dtb,
            writable=False,
            gic_version=2,
        )
        return argv + ["-net", "none"]
    if arch == "x86_64":
        return build_qemu_x86(
            firmware=firmware,
            image=image,
            smp=cpus,
            serial="stdio",
            snapshot=True,
            qemu=qemu or "qemu-system-x86_64",
            extra=("-net", "none"),
        )
    raise ValueError(f"Unsupported arch: {arch}")


def run_e2e(
    *,
    arch: str,
    image: str,
    firmware: str,
    qemu: str | None,
    cpus: int,
    timeout: float,
    auto_run: bool = False,
) -> tuple[bool, str]:
    with tempfile.TemporaryDirectory(prefix=f"af-unix-{arch}-") as tmp:
        work_dir = Path(tmp)
        argv = build_argv(
            arch=arch,
            image=image,
            firmware=firmware,
            qemu=qemu,
            cpus=cpus,
            work_dir=work_dir,
        )
        session = ProcessSession(
            argv=argv,
            run_dir=work_dir / "run",
            timeout_s=timeout,
            writable_stdin=True,
        )
        try:
            session.start()
            if not auto_run:
                if arch == "aarch64":
                    session.wait_for(
                        lambda text: parse_product_boot_evidence(
                            text, check_shell_io=False
                        )[0]
                        or bool(FATAL_RE.search(text))
                    )
                else:
                    session.wait_for(
                        lambda text: bool(PROMPT_RE.search(text))
                        or bool(FATAL_RE.search(text))
                    )

                if session.timed_out:
                    return False, f"Timed out waiting for guest shell:\n{session.text[-1200:]}"
                if FATAL_RE.search(session.text):
                    return False, f"Fatal/panic during boot:\n{session.text[-1200:]}"

                _send_paced(session, "/bin/test_af_unix\n")
            session.wait_for(
                lambda text: bool(
                    PASS_LINE_RE.search(text)
                    or FAIL_LINE_RE.search(text)
                    or FATAL_RE.search(text)
                )
            )
            transcript = session.text
        finally:
            session.stop()

    if FATAL_RE.search(transcript):
        return False, f"Kernel panic/fatal detected:\n{transcript[-1200:]}"
    if FAIL_LINE_RE.search(transcript):
        return False, f"test_af_unix reported FAIL:\n{transcript[-1200:]}"
    if not PASS_LINE_RE.search(transcript):
        return False, f"Missing 'test_af_unix: PASS' line:\n{transcript[-1200:]}"
    return True, "test_af_unix: PASS"


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Run offline AF_UNIX E2E probe in QEMU (aarch64 or x86_64)."
    )
    parser.add_argument("--arch", choices=("aarch64", "x86_64"), required=True)
    parser.add_argument("--image", required=True, help="Path to OS01 disk image")
    parser.add_argument("--firmware", default="", help="Path to UEFI firmware")
    parser.add_argument("--qemu", default="", help="QEMU binary override")
    parser.add_argument("--cpus", type=int, default=2)
    parser.add_argument("--timeout", type=float, default=DEFAULT_TIMEOUT_SECONDS)
    parser.add_argument(
        "--auto-run",
        action="store_true",
        help="Image runs /bin/test_af_unix directly from inittab (no shell prompt)",
    )
    args = parser.parse_args(argv)

    firmware = args.firmware or _default_firmware(args.arch)
    ok, msg = run_e2e(
        arch=args.arch,
        image=args.image,
        firmware=firmware,
        qemu=args.qemu or None,
        cpus=args.cpus,
        timeout=args.timeout,
        auto_run=args.auto_run,
    )
    if ok:
        print(f"[af-unix-e2e:{args.arch}] PASS: {msg}")
        return 0
    print(f"[af-unix-e2e:{args.arch}] FAIL: {msg}", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())
