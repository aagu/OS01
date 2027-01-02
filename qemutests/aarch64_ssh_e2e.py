#!/usr/bin/env python3
"""AArch64 QEMU SSH login acceptance runner.

Boots an ``IMAGE_SET=ssh`` aarch64 image from a private scratch copy whose
only injected credential is a throwaway ed25519 public key under
``/root/.ssh/authorized_keys``; exposes QEMU user-net host forwarding
``127.0.0.1:2222 -> :22`` and verifies an actual root SSH login, remote
shell execution, PID 1, and runtime generation of the Dropbear host key.
"""

from __future__ import annotations

import argparse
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
if str(_ROOT) not in sys.path:
    sys.path.insert(0, str(_ROOT))

from qemutests.aarch64_uefi_smp import generate_diagnostic_dtb  # noqa: E402
from qemutests.boot_suite import file_sha256, write_suite_report  # noqa: E402
from qemutests.harness.disk_inspect import (  # noqa: E402
    extract_ext2_partition,
    find_e2fsprogs_tool,
    splice_ext2_partition,
)
from qemutests.harness.machine import MachineProfile, MachineSession  # noqa: E402
from qemutests.harness.result import RunArchive  # noqa: E402

SUITE_ID = "aarch64-ssh"
DEFAULT_PORT = 2222
DEFAULT_TIMEOUT_SECONDS = 120.0
POLL_INTERVAL = 1.0
SSH_CONNECT_TIMEOUT = 3

SSH_OPTIONS = (
    "-o", "BatchMode=yes",
    "-o", "StrictHostKeyChecking=no",
    "-o", "UserKnownHostsFile=/dev/null",
    "-o", "GlobalKnownHostsFile=/dev/null",
    "-o", "IdentitiesOnly=yes",
    "-o", f"ConnectTimeout={SSH_CONNECT_TIMEOUT}",
    "-o", "LogLevel=ERROR",
)

STEP_NAMES = ("login", "shell_arch", "pid1", "runtime_hostkey", "inittab")


def _debugfs(slice_path: Path, request: str, *, check: bool = True) -> subprocess.CompletedProcess:
    debugfs = find_e2fsprogs_tool("debugfs")
    result = subprocess.run(
        [debugfs, "-w", "-R", request, str(slice_path)],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    if check and result.returncode != 0:
        raise RuntimeError(
            f"debugfs {request!r} failed rc={result.returncode}: "
            f"{(result.stderr or result.stdout).strip()}"
        )
    return result


def _debugfs_stat(slice_path: Path, guest_path: str) -> bool:
    debugfs = find_e2fsprogs_tool("debugfs")
    result = subprocess.run(
        [debugfs, "-R", f"stat {guest_path}", str(slice_path)],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
    )
    return "Inode:" in result.stdout


def inject_authorized_keys_slice(slice_path: str | Path, pubkey_text: str) -> None:
    """Write /root/.ssh/authorized_keys (0600) into an ext2 filesystem slice."""
    slice_path = Path(slice_path)
    with tempfile.TemporaryDirectory(prefix="os01-ssh-key-") as td:
        pub_host = Path(td) / "authorized_keys"
        content = pubkey_text if pubkey_text.endswith("\n") else pubkey_text + "\n"
        pub_host.write_text(content, encoding="utf-8")
        for req in ("mkdir /root", "mkdir /root/.ssh"):
            _debugfs(slice_path, req, check=False)
        _debugfs(slice_path, "rm /root/.ssh/authorized_keys", check=False)
        _debugfs(slice_path, f"write {pub_host} /root/.ssh/authorized_keys")
        _debugfs(slice_path, "sif /root/.ssh/authorized_keys mode 0100600")


def inspect_source_image(image_path: str | Path) -> dict:
    """Inspect the offline image for dropbear and forbidden credentials."""
    with tempfile.TemporaryDirectory(prefix="os01-ssh-inspect-") as td:
        slice_path = Path(td) / "rootfs.ext2"
        extract_ext2_partition(image_path, slice_path)
        return {
            "dropbear_present": _debugfs_stat(slice_path, "/bin/dropbear"),
            "authorized_keys_present": _debugfs_stat(
                slice_path, "/root/.ssh/authorized_keys"
            ),
            "host_key_present": _debugfs_stat(
                slice_path, "/etc/dropbear/dropbear_ed25519_host_key"
            ),
        }


def prepare_ssh_scratch(
    base_image: str | Path, out_image: str | Path, pubkey_text: str
) -> Path:
    """Clone base_image and inject only authorized_keys into its ext2 rootfs."""
    out = Path(out_image)
    out.parent.mkdir(parents=True, exist_ok=True)
    result = subprocess.run(
        ["cp", "--reflink=auto", str(base_image), str(out)],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    if result.returncode != 0:
        shutil.copy2(base_image, out)
    with tempfile.TemporaryDirectory(prefix="os01-ssh-scratch-") as td:
        slice_path = Path(td) / "rootfs.ext2"
        _, offset, _ = extract_ext2_partition(out, slice_path)
        inject_authorized_keys_slice(slice_path, pubkey_text)
        splice_ext2_partition(out, slice_path, offset)
    return out


def _ssh_command(
    port: int, key_path: Path, remote_command: str, timeout: float = 20.0
) -> dict:
    try:
        completed = subprocess.run(
            [
                "ssh",
                *SSH_OPTIONS,
                "-p",
                str(port),
                "-i",
                str(key_path),
                "root@127.0.0.1",
                remote_command,
            ],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            timeout=timeout,
        )
        return {
            "rc": completed.returncode,
            "stdout": completed.stdout,
            "stderr": completed.stderr,
        }
    except subprocess.TimeoutExpired:
        return {"rc": -1, "stdout": "", "stderr": "ssh command timed out"}
    except OSError as exc:
        return {"rc": -1, "stdout": "", "stderr": str(exc)}


def validate_evidence(evidence: dict) -> list[str]:
    errors: list[str] = []
    if evidence.get("profile") not in (None, "aarch64-clang"):
        errors.append(f"profile must be aarch64-clang, got {evidence.get('profile')!r}")
    port = evidence.get("port")
    if not isinstance(port, int) or not (1 <= port <= 65535):
        errors.append(f"port must be 1..65535, got {port!r}")
    precheck = evidence.get("source_image_precheck") or {}
    if not precheck.get("dropbear_present"):
        errors.append("source image precheck: /bin/dropbear is missing")
    if precheck.get("authorized_keys_present"):
        errors.append("source image precheck: authorized_keys must not be embedded")
    if precheck.get("host_key_present"):
        errors.append("source image precheck: Dropbear host key must not be embedded")
    before = evidence.get("image_sha256_before")
    after = evidence.get("image_sha256_after")
    if not before or not after or before != after:
        errors.append(
            "source image sha256 digest changed or missing "
            f"(before={before}, after={after})"
        )
    steps = evidence.get("steps") or {}
    for name in STEP_NAMES:
        if name not in steps:
            errors.append(f"missing SSH step: {name}")
    login = steps.get("login")
    if login is not None:
        if login.get("rc") != 0:
            errors.append(f"login: ssh failed rc={login.get('rc')} stderr={login.get('stderr')!r}")
        elif not re.search(r"(?m)^SSH_OK\s*$", login.get("stdout", "")):
            errors.append(f"login: missing SSH_OK output: {login.get('stdout')!r}")
    shell = steps.get("shell_arch")
    if shell is not None:
        stdout = shell.get("stdout", "")
        if shell.get("rc") != 0:
            errors.append(f"shell_arch: rc={shell.get('rc')} stderr={shell.get('stderr')!r}")
        for marker in ("SSH_SH_OK", "SSH_SH_SUB_OK"):
            if marker not in stdout:
                errors.append(f"shell_arch: missing {marker}: {stdout!r}")
        if "aarch64" not in stdout:
            errors.append(f"shell_arch: uname does not report aarch64: {stdout!r}")
    pid1 = steps.get("pid1")
    if pid1 is not None:
        stdout = pid1.get("stdout", "")
        if pid1.get("rc") != 0:
            errors.append(f"pid1: rc={pid1.get('rc')} stderr={pid1.get('stderr')!r}")
        if not re.search(r"Name:\s*init\b", stdout):
            errors.append(f"pid1: /proc/1/status does not name init: {stdout!r}")
        if not re.search(r"Pid:\s*1\b", stdout):
            errors.append(f"pid1: /proc/1/status does not report Pid 1: {stdout!r}")
    hostkey = steps.get("runtime_hostkey")
    if hostkey is not None:
        stdout = hostkey.get("stdout", "")
        if hostkey.get("rc") != 0:
            errors.append(f"runtime_hostkey: rc={hostkey.get('rc')} stderr={hostkey.get('stderr')!r}")
        if "dropbear_ed25519_host_key" not in stdout:
            errors.append(f"runtime_hostkey: host key path missing: {stdout!r}")
        if "HOSTKEY_OK" not in stdout:
            errors.append(f"runtime_hostkey: runtime host key is missing or empty: {stdout!r}")
    inittab = steps.get("inittab")
    if inittab is not None:
        stdout = inittab.get("stdout", "")
        if inittab.get("rc") != 0:
            errors.append(f"inittab: rc={inittab.get('rc')} stderr={inittab.get('stderr')!r}")
        if "/bin/dropbear -R -F" not in stdout:
            errors.append(f"inittab: missing dropbear sshd startup: {stdout!r}")
        if "/bin/mkdir /etc/dropbear" not in stdout:
            errors.append(f"inittab: missing dropbear dir startup: {stdout!r}")
    return errors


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


def _generate_ssh_key(run_dir: Path) -> tuple[Path, str]:
    for tool in ("ssh", "ssh-keygen"):
        if shutil.which(tool) is None:
            raise RuntimeError(f"host {tool!r} client is required for aarch64 SSH E2E")
    key_path = run_dir / "id_ed25519"
    if key_path.exists():
        key_path.unlink()
    pub_path = run_dir / "id_ed25519.pub"
    if pub_path.exists():
        pub_path.unlink()
    completed = subprocess.run(
        ["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-f", str(key_path)],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    if completed.returncode != 0:
        raise RuntimeError(f"ssh-keygen failed: {completed.stderr.strip()}")
    key_path.chmod(0o600)
    pubkey = pub_path.read_text(encoding="utf-8").strip()
    if not pubkey.startswith("ssh-ed25519 "):
        raise RuntimeError("ssh-keygen did not produce an ed25519 public key")
    return key_path, pubkey


def run(args: argparse.Namespace) -> int:
    started = time.monotonic()
    archive = RunArchive.create(Path(args.build_dir), SUITE_ID)
    errors: list[str] = []
    steps: dict[str, dict] = {}
    precheck: dict = {}
    source_sha_before = file_sha256(args.image)
    source_sha_after = None
    key_path: Path | None = None
    session: MachineSession | None = None
    attempts = 0

    if source_sha_before is None:
        errors.append(f"source image missing or unreadable: {args.image}")
    if args.profile != "aarch64-clang":
        errors.append(f"test-aarch64-ssh requires PROFILE=aarch64-clang, got {args.profile!r}")
    if not (1 <= args.port <= 65535):
        errors.append(f"invalid SSH port {args.port}")

    try:
        if not errors:
            precheck = inspect_source_image(args.image)
            if not precheck["dropbear_present"]:
                errors.append("source image precheck: /bin/dropbear is missing")
            if precheck["authorized_keys_present"]:
                errors.append("source image precheck: authorized_keys must not be embedded")
            if precheck["host_key_present"]:
                errors.append("source image precheck: Dropbear host key must not be embedded")
        if not errors:
            key_path, pubkey = _generate_ssh_key(archive.run_dir)
            scratch = prepare_ssh_scratch(args.image, archive.run_dir / "scratch.img", pubkey)
            firmware = _prepare_aarch64_firmware(args.firmware, archive.run_dir)
            net_args = [
                "-global",
                "virtio-mmio.force-legacy=off",
                "-device",
                "virtio-net-device,netdev=net0",
                "-netdev",
                f"user,id=net0,hostfwd=tcp:127.0.0.1:{args.port}-:22",
            ]
            dtb = generate_diagnostic_dtb(
                args.qemu,
                str(archive.run_dir),
                1,
                ram_mib=512,
                gic_version=2,
                extra_qemu_args=net_args,
            )
            profile = MachineProfile(
                arch="aarch64",
                firmware=firmware,
                image=str(scratch),
                cpus=1,
                memory="512",
                snapshot=False,
                writable=True,
                pvpanic=True,
                no_shutdown=True,
                modern_virtio_mmio=True,
                gic_version=2,
                dtb=dtb,
                qemu_bin=args.qemu,
                extra_qemu_args=net_args,
            )
            session = MachineSession(profile, run_dir=archive.run_dir, timeout_s=args.timeout)
            session.start()
            session.wait_for(
                lambda text: "init: running as PID 1" in text,
                timeout=min(60.0, float(args.timeout)),
            )
            deadline = started + float(args.timeout)
            while time.monotonic() < deadline:
                attempts += 1
                result = _ssh_command(args.port, key_path, "echo SSH_OK", timeout=10.0)
                if result["rc"] == 0 and "SSH_OK" in result["stdout"]:
                    steps["login"] = result
                    break
                steps["login"] = result
                time.sleep(POLL_INTERVAL)
            if steps.get("login", {}).get("rc") == 0 and "SSH_OK" in steps["login"].get("stdout", ""):
                commands = {
                    "shell_arch": "echo SSH_SH_OK; /bin/sh -c 'echo SSH_SH_SUB_OK'; uname -a",
                    "pid1": "cat /proc/1/status",
                    "runtime_hostkey": (
                        "ls -l /etc/dropbear/dropbear_ed25519_host_key; "
                        "test -s /etc/dropbear/dropbear_ed25519_host_key && echo HOSTKEY_OK"
                    ),
                    "inittab": "cat /etc/inittab.d/30-dropbear.conf",
                }
                for step_name, remote_cmd in commands.items():
                    steps[step_name] = _ssh_command(args.port, key_path, remote_cmd)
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

    source_sha_after = file_sha256(args.image)
    serial_text = session.text if session is not None else ""
    if re.search(r"Kernel panic|kernel panic|---\[ end Kernel panic", serial_text):
        errors.append("kernel panic observed in serial log")
    evidence = {
        "suite": SUITE_ID,
        "profile": args.profile,
        "port": args.port,
        "attempts": attempts,
        "source_image_precheck": precheck,
        "steps": steps,
        "image_sha256_before": source_sha_before,
        "image_sha256_after": source_sha_after,
    }
    if not errors:
        errors.extend(validate_evidence(evidence))
    evidence["errors"] = list(errors)
    try:
        (archive.run_dir / "ssh.json").write_text(
            json.dumps(evidence, indent=2) + "\n", encoding="utf-8"
        )
    except OSError as exc:
        errors.append(f"failed to write ssh.json: {exc}")

    errors = list(dict.fromkeys(errors))
    ok = not errors
    argv = list(getattr(args, "argv", sys.argv))
    report_ok = write_suite_report(
        archive,
        suite=SUITE_ID,
        argv=argv,
        profile=args.profile,
        session=session,
        started_monotonic=started,
        status="PASS" if ok else "FAIL",
        runner_exit_code=0 if ok else 1,
        errors=errors,
        cpu=1,
        memory_mib=512,
        firmware=args.firmware,
        image=args.image,
        image_sha256_before=source_sha_before,
        image_sha256_after=source_sha_after,
        failure_class=None if ok else "aarch64_ssh_e2e_fail",
        proto_version=2,
    )
    if not report_ok:
        print("[aarch64-ssh-e2e] ERROR: failed to write result.json", file=sys.stderr)
        return 1
    if ok:
        print(f"[aarch64-ssh-e2e] PASS: {SUITE_ID} (port={args.port})")
        return 0
    for err in errors:
        print(f"[aarch64-ssh-e2e] FAIL: {err}", file=sys.stderr)
    return 1


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--profile", default="aarch64-clang")
    parser.add_argument("--qemu", required=True)
    parser.add_argument("--firmware", required=True)
    parser.add_argument("--image", required=True)
    parser.add_argument("--build-dir", required=True)
    parser.add_argument("--port", type=int, default=DEFAULT_PORT)
    parser.add_argument("--timeout", type=float, default=DEFAULT_TIMEOUT_SECONDS)
    args = parser.parse_args(argv)
    args.argv = argv if argv is not None else sys.argv
    return run(args)


if __name__ == "__main__":
    sys.exit(main())
