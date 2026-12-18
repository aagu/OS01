#!/usr/bin/env python3
"""AArch64 and x86_64 QEMU end-to-end verification harness for ospkg.

Boots OS01 (AArch64 or x86_64) in QEMU with SLIRP networking and a writable
GPT disk image (FAT32 ESP + ext2 rootfs), serves a live HTTP package repository
from the host, and verifies:

  1. /proc/platform matches the target platform (qemu-virt / x86_64-uefi) and
     /proc/boot_id is a non-empty UUID v4.
  2. ospkg update / list / install (user .tar.zst + config .tar.lz4 over HTTP).
  3. OS01_SYSTEST failpoint injection (OSPKG_TEST_FAIL_AT=COMMIT_MID -> exit 99)
     followed by ospkg recover rolling back to v1.
  4. ospkg upgrade v1 -> v2:
     - orphan file removal on user package;
     - 3-way hash local-edit protection (.ospkg.new) on config package.
  5. ospkg rollback demo -> v1.
  6. ospkg install kernel-<platform> -> FAT32 atomic /boot/KERNEL.{ELF,BIN}
     update, /boot/KERNEL.BAK backup, and reboot_pending flag creation.
  7. Cold reboot on the same writable disk image -> new /proc/boot_id ->
     ospkg recover automatically clears reboot_pending.
"""

import argparse
import hashlib
import io
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import threading
import time
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

_ROOT = Path(__file__).resolve().parents[1]
if str(_ROOT) not in sys.path:
    sys.path.insert(0, str(_ROOT))

from qemutests.aarch64_uefi_smp import generate_diagnostic_dtb  # noqa: E402
from qemutests.aarch64_user_runtime import parse_product_boot_evidence, qemu_command  # noqa: E402
from qemutests.harness.disk_inspect import check_ext2_fsck  # noqa: E402
from qemutests.harness.process import ProcessSession  # noqa: E402
from qemutests.harness.proto_v2 import TestChanReader  # noqa: E402
from qemutests.harness.qemu_cmd import build_qemu_x86  # noqa: E402
from scripts.mk_pkg_repo import COMPRESSION_EXT, compress_tar_bytes  # noqa: E402

PL011_CHUNK_BYTES = 8
PL011_CHUNK_DELAY_SECONDS = 0.05
DEFAULT_TIMEOUT_SECONDS = 180.0

FATAL_RE = re.compile(r"(\bFATAL\b|\bPANIC\b|\bOops\b|kernel panic)", re.I)

BUSYBOX_APPLETS = (
    "sh",
    "wget",
    "gunzip",
    "cat",
    "ls",
    "mkdir",
    "rm",
    "mv",
    "cp",
    "echo",
    "printf",
    "head",
    "tail",
    "find",
    "ln",
    "test",
    "[",
    "sleep",
)

ARCH_CONFIG = {
    "aarch64": {
        "profile": "aarch64-clang",
        "platform": "qemu-virt",
        "efi_name": "BOOTAA64.EFI",
        "kernel_artifact": "kernel.elf",
        "kernel_boot_path": "/boot/KERNEL.ELF",
        "default_qemu": "qemu-system-aarch64",
    },
    "x86_64": {
        "profile": "x86_64-clang",
        "platform": "x86_64-uefi",
        "efi_name": "BOOTX64.EFI",
        "kernel_artifact": "kernel.bin",
        "kernel_boot_path": "/boot/KERNEL.BIN",
        "default_qemu": "qemu-system-x86_64",
    },
}


def _default_firmware(arch: str) -> str:
    cfg = ARCH_CONFIG[arch]
    fw_name = "QEMU_EFI.fd" if arch == "aarch64" else "OVMF.fd"
    build_fw = _ROOT / "build" / cfg["profile"] / "firmware" / fw_name
    if build_fw.exists():
        return str(build_fw)
    if arch == "aarch64":
        candidates = (
            Path("/usr/share/OVMF/aarch64/QEMU_EFI.fd"),
            Path("/usr/share/OVMF/aa64/AAVMF_CODE.fd"),
            Path("/usr/share/edk2/aarch64/QEMU_EFI.fd"),
        )
    else:
        candidates = (
            Path("/usr/share/ovmf/OVMF.fd"),
            Path("/usr/share/OVMF/OVMF_CODE.fd"),
            Path("/usr/share/OVMF/OVMF_CODE_4M.fd"),
            Path("/usr/share/OVMF/x64/OVMF_CODE.4m.fd"),
            Path("/usr/share/edk2/x64/OVMF.4m.fd"),
            Path("/usr/share/edk2/x64/OVMF_CODE.4m.fd"),
        )
    for cand in candidates:
        if cand.exists():
            return str(cand)
    return str(build_fw)


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _build_pkg_archive(
    name: str,
    version: str,
    arch: str,
    platform: str,
    pkg_type: str,
    files: dict[str, tuple[bytes, int]],
    deps: str = "-",
    compression: str = "zstd",
    build_dir: Path | None = None,
) -> tuple[bytes, str]:
    """Build a deterministic compressed POSIX ustar package and return (bytes, sha256)."""
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w", format=tarfile.USTAR_FORMAT) as tf:
        reboot_req = 1 if pkg_type in ("kernel", "boot") else 0
        pkginfo_lines = [
            "pkg_format=1",
            f"name={name}",
            f"version={version}",
            f"arch={arch}",
            f"platform={platform}",
            f"type={pkg_type}",
            f"reboot_required={reboot_req}",
            f"deps={deps if deps else '-'}",
        ]
        pkginfo_bytes = ("\n".join(pkginfo_lines) + "\n").encode("utf-8")

        ti = tarfile.TarInfo("PKGINFO")
        ti.size = len(pkginfo_bytes)
        ti.mode = 0o644
        ti.mtime = 0
        ti.uid = 0
        ti.gid = 0
        ti.uname = "root"
        ti.gname = "root"
        tf.addfile(ti, io.BytesIO(pkginfo_bytes))

        for rel_path in sorted(files.keys()):
            content, mode = files[rel_path]
            arcname = "rootfs/" + rel_path.lstrip("/")
            fi = tarfile.TarInfo(arcname)
            fi.size = len(content)
            fi.mode = mode
            fi.mtime = 0
            fi.uid = 0
            fi.gid = 0
            fi.uname = "root"
            fi.gname = "root"
            tf.addfile(fi, io.BytesIO(content))

    profile = ARCH_CONFIG[arch]["profile"]
    raw = compress_tar_bytes(
        buf.getvalue(),
        compression,
        build_dir=build_dir or (_ROOT / "build" / profile),
    )
    return raw, _sha256_bytes(raw)


class QuietHandler(SimpleHTTPRequestHandler):
    def log_message(self, format, *args):  # noqa: A002
        pass


class RepoServer:
    """Host-side HTTP server serving a mutable pkg-repo/<arch>/ tree."""

    def __init__(self, root_dir: Path, arch: str = "aarch64"):
        self.root_dir = root_dir
        self.arch = arch
        self.repo_dir = root_dir / "pkg-repo" / arch
        self.repo_dir.mkdir(parents=True, exist_ok=True)
        handler = partial(QuietHandler, directory=str(self.root_dir))
        self.httpd = ThreadingHTTPServer(("127.0.0.1", 0), handler)
        self.port = self.httpd.server_address[1]
        self.thread = threading.Thread(target=self.httpd.serve_forever, daemon=True)

    def start(self) -> None:
        self.thread.start()

    def stop(self) -> None:
        if self.thread.is_alive():
            self.httpd.shutdown()
        self.httpd.server_close()

    def publish(self, packages: list[dict]) -> None:
        """Write compressed package archives (.tar.zst/.tar.lz4/.tar.gz) and atomic INDEX.txt."""
        lines = []
        for pkg in packages:
            comp = pkg.get("compression", "zstd")
            ext = COMPRESSION_EXT[comp]
            raw, digest = _build_pkg_archive(
                name=pkg["name"],
                version=pkg["version"],
                arch=self.arch,
                platform=pkg["platform"],
                pkg_type=pkg["type"],
                files=pkg["files"],
                deps=pkg.get("deps", "-"),
                compression=comp,
            )
            fname = f"{pkg['name']}-{pkg['version']}-{self.arch}{ext}"
            (self.repo_dir / fname).write_bytes(raw)
            lines.append(
                "\t".join(
                    [
                        pkg["name"],
                        pkg["version"],
                        self.arch,
                        pkg["platform"],
                        pkg["type"],
                        str(len(raw)),
                        digest,
                        fname,
                        pkg.get("deps", "-"),
                    ]
                )
            )
        idx_tmp = self.repo_dir / "INDEX.txt.tmp"
        idx_tmp.write_text("\n".join(lines) + "\n", encoding="utf-8")
        idx_tmp.replace(self.repo_dir / "INDEX.txt")


def _send_paced(session: ProcessSession, payload: bytes) -> None:
    for offset in range(0, len(payload), PL011_CHUNK_BYTES):
        session.send(payload[offset : offset + PL011_CHUNK_BYTES])
        time.sleep(PL011_CHUNK_DELAY_SECONDS)


def _has_shell_prompt(text: str) -> bool:
    return text.endswith("# ") or "\n# " in text


def _run_cmd(session: ProcessSession, cmd: str, marker: str, timeout: float = 45.0) -> str:
    """Send a shell command followed by a unique marker and return the new output slice."""
    _ = timeout
    full = f"{cmd}; echo {marker}:$?\n".encode("utf-8")
    _send_paced(session, full)

    pattern = re.compile(rf"(?:^|\r|\n){re.escape(marker)}:(\d+)\r?$", re.M)
    chunk = session.wait_for(lambda text: bool(pattern.search(text)))
    if session.timed_out or not pattern.search(chunk):
        raise TimeoutError(
            f"Timed out waiting for marker {marker!r} after command: {cmd}\n"
            f"Recent output:\n{session.text[-1200:]}"
        )
    return chunk


def _extract_rc(output: str, marker: str) -> int:
    m = re.search(rf"(?:^|\r|\n){re.escape(marker)}:(\d+)\r?$", output, re.M)
    if not m:
        raise AssertionError(f"Missing exit marker {marker!r} in:\n{output}")
    return int(m.group(1))


def build_minimal_disk(work_dir: Path, repo_port: int, arch: str = "aarch64") -> Path:
    """Construct a writable bootable disk image for ospkg E2E via mkdisk."""
    cfg = ARCH_CONFIG[arch]
    build = _ROOT / "build" / cfg["profile"]
    mkdisk = build / "host-tools" / "mkdisk"
    efi = build / "artifacts" / "uefi" / cfg["efi_name"]
    if not efi.exists():
        efi = build / "uefi" / cfg["efi_name"]
    kernel = build / "artifacts" / cfg["kernel_artifact"]
    e2e_bin = build / "user" / "e2e_minimal"
    systest_bin = build / "artifacts" / "user" / "systest"
    if not (e2e_bin / "init.elf").exists():
        e2e_bin = build / "user" / "systest" if (build / "user" / "systest" / "init.elf").exists() else systest_bin
    sysroot_lib = build / "sysroot" / "usr" / "lib"

    required = [
        mkdisk,
        efi,
        kernel,
        e2e_bin / "init.elf",
        e2e_bin / "ldso.elf",
        e2e_bin / "reboot.elf",
        e2e_bin / "poweroff.elf",
        e2e_bin / "hello.elf",
        sysroot_lib / "libc.so",
        systest_bin / "busybox.elf",
        systest_bin / "ospkg.elf",
    ]
    missing = [str(p) for p in required if not p.exists()]
    if missing:
        raise FileNotFoundError(f"Missing required build artifacts for {arch} E2E disk: {missing}")

    inittab = work_dir / "inittab"
    inittab.write_text("tty1:respawn:/bin/sh\n", encoding="utf-8")

    sources_conf = work_dir / "sources.conf"
    sources_conf.write_text(f"http://10.0.2.2:{repo_port}/pkg-repo\n", encoding="utf-8")

    manifest = work_dir / "rootfs.manifest"
    entries = [
        f"file\t/bin/init\t{e2e_bin / 'init.elf'}\t0755",
        f"file\t/bin/busybox\t{systest_bin / 'busybox.elf'}\t0755",
        f"file\t/bin/ospkg\t{systest_bin / 'ospkg.elf'}\t0755",
        f"file\t/bin/reboot\t{e2e_bin / 'reboot.elf'}\t0755",
        f"file\t/bin/poweroff\t{e2e_bin / 'poweroff.elf'}\t0755",
        f"file\t/bin/hello\t{e2e_bin / 'hello.elf'}\t0755",
        f"file\t/lib/ld.so\t{e2e_bin / 'ldso.elf'}\t0755",
        f"file\t/lib/libc.so\t{sysroot_lib / 'libc.so'}\t0755",
        f"file\t/etc/inittab\t{inittab}\t0644",
        f"file\t/etc/passwd\t{_ROOT / 'config' / 'passwd'}\t0644",
        f"file\t/var/lib/pkg/sources.conf\t{sources_conf}\t0644",
    ]
    for applet in BUSYBOX_APPLETS:
        entries.append(f"symlink\t/bin/{applet}\tbusybox")
    manifest.write_text("\n".join(entries) + "\n", encoding="utf-8")

    disk_img = work_dir / "disk.img"
    mk_tmp = work_dir / "mkdisk-tmp"
    mk_tmp.mkdir(parents=True, exist_ok=True)
    cmd = [
        str(mkdisk),
        "--output", str(disk_img),
        "--efi", str(efi),
        "--temp-dir", str(mk_tmp),
        "--rootfs-manifest", str(manifest),
        "--esp-kernel-src", str(kernel),
    ]
    if arch == "aarch64":
        cmd.extend([
            "--esp-kernel", "kernel.elf",
            "--esp-config", str(_ROOT / "config" / "aarch64" / "uefi-qemu-virt.txt"),
        ])
    subprocess.run(cmd, check=True)
    return disk_img


def _boot_session(
    arch: str,
    qemu: str,
    firmware: Path,
    disk: Path,
    dtb: Path | None,
    run_dir: Path,
    timeout: float,
) -> ProcessSession:
    if arch == "aarch64":
        assert dtb is not None
        extra = (
            "-global", "virtio-mmio.force-legacy=off",
            "-device", "virtio-net-device,netdev=net0",
            "-netdev", "user,id=net0,dhcpstart=10.0.2.20",
            "-chardev", f"file,id=os01test,path={run_dir / 'testchan.log'}",
            "-device", "virtio-serial-device",
            "-device", "virtconsole,chardev=os01test",
        )
        argv = qemu_command(
            qemu,
            1,
            str(disk),
            str(firmware),
            str(dtb),
            writable=True,
            gic_version=2,
        ) + list(extra)
        session = ProcessSession(argv, run_dir, timeout, writable_stdin=True)
        session.start()
        session.wait_for(lambda text: parse_product_boot_evidence(text, check_shell_io=False)[0] and _has_shell_prompt(text))
    else:
        argv = build_qemu_x86(
            qemu=qemu,
            firmware=str(firmware),
            image=str(disk),
            smp=1,
            serial="stdio",
            snapshot=False,
            machine="q35",
            memory="512",
            testchan_log=str(run_dir / "testchan.log"),
            pvpanic=True,
            extra=(
                "-netdev", "user,id=net0,dhcpstart=10.0.2.20",
                "-device", "e1000,netdev=net0",
            ),
        )
        session = ProcessSession(argv, run_dir, timeout, writable_stdin=True)
        session.start()
        session.wait_for(_has_shell_prompt)

    if session.timed_out:
        raise TimeoutError(f"Timed out waiting for shell prompt.\nSerial:\n{session.text[-1500:]}")
    return session


def run_e2e(args) -> int:
    arch = args.arch
    cfg = ARCH_CONFIG[arch]
    platform = cfg["platform"]
    kernel_pkg_name = f"kernel-{platform}"
    kernel_boot_path = cfg["kernel_boot_path"]

    work_dir = Path(tempfile.mkdtemp(prefix=f"os01-ospkg-e2e-{arch}-"))
    print(f"[ospkg-e2e] arch={arch} platform={platform} work_dir={work_dir}")
    server = RepoServer(work_dir / "http", arch=arch)
    kernel_bytes = (_ROOT / "build" / cfg["profile"] / "artifacts" / cfg["kernel_artifact"]).read_bytes()

    try:
        # Publish v1 repo
        server.publish(
            [
                {
                    "name": "demo",
                    "version": "1.0.0",
                    "platform": "any",
                    "type": "user",
                    "files": {
                        "/usr/share/demo/ver.txt": (b"demo-v1\n", 0o644),
                        "/usr/share/demo/orphan.txt": (b"old-orphan\n", 0o644),
                    },
                },
                {
                    "name": "cfg",
                    "version": "1.0.0",
                    "compression": "lz4",
                    "platform": "any",
                    "type": "config",
                    "files": {
                        "/etc/cfg.conf": (b"default=v1\n", 0o644),
                    },
                },
            ]
        )
        server.start()
        print(f"[ospkg-e2e] HTTP repo serving on 127.0.0.1:{server.port}")

        disk = build_minimal_disk(work_dir, server.port, arch=arch)
        dtb: Path | None = None
        if arch == "aarch64":
            extra = (
                "-global", "virtio-mmio.force-legacy=off",
                "-device", "virtio-net-device,netdev=net0",
                "-netdev", "user,id=net0,dhcpstart=10.0.2.20",
            )
            dtb = Path(
                generate_diagnostic_dtb(
                    args.qemu,
                    str(work_dir),
                    1,
                    ram_mib=512,
                    gic_version=2,
                    extra_qemu_args=extra,
                )
            )

        # ── Boot 1 ────────────────────────────────────────────────────────
        print(f"[ospkg-e2e] Boot 1: starting QEMU {arch}...")
        boot1_dir = work_dir / "boot1"
        boot1_dir.mkdir(exist_ok=True)
        s1 = _boot_session(arch, args.qemu, Path(args.firmware), disk, dtb, boot1_dir, args.timeout)
        try:
            out = _run_cmd(s1, "cat /proc/platform", "M_PLAT")
            assert _extract_rc(out, "M_PLAT") == 0
            assert platform in out, f"Expected {platform} in /proc/platform, got:\n{out}"
            print(f"[ospkg-e2e] PASS: /proc/platform == {platform}")

            out = _run_cmd(s1, "cat /proc/boot_id", "M_BID1")
            assert _extract_rc(out, "M_BID1") == 0
            m_uuid = re.search(r"[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}", out)
            assert m_uuid, f"Expected UUID v4 in /proc/boot_id, got:\n{out}"
            boot_id_1 = m_uuid.group(0)
            print(f"[ospkg-e2e] PASS: /proc/boot_id (boot 1) = {boot_id_1}")

            # 1. ospkg update + list + install v1
            # lwIP DHCP completes asynchronously after the shell prompt; wait
            # until the HTTP repo is reachable before invoking ospkg.
            _run_cmd(
                s1,
                "i=0; while ! wget -q -O /dev/null "
                f"http://10.0.2.2:{server.port}/pkg-repo/{arch}/INDEX.txt; do "
                "i=$((i+1)); [ $i -ge 20 ] && break; sleep 1; done",
                "M_NET",
            )
            out = _run_cmd(s1, "ospkg update", "M_UPD1")
            assert _extract_rc(out, "M_UPD1") == 0, f"ospkg update failed:\n{out}"
            out = _run_cmd(s1, "ospkg list", "M_LIST1")
            assert _extract_rc(out, "M_LIST1") == 0
            assert "demo" in out and "cfg" in out, f"Expected demo and cfg in list:\n{out}"

            out = _run_cmd(s1, "ospkg install demo && ospkg install cfg", "M_INST1")
            assert _extract_rc(out, "M_INST1") == 0, f"ospkg install failed:\n{out}"

            out = _run_cmd(s1, "cat /usr/share/demo/ver.txt; cat /usr/share/demo/orphan.txt; cat /etc/cfg.conf", "M_CHK1")
            assert "demo-v1" in out and "old-orphan" in out and "default=v1" in out, f"v1 files mismatch:\n{out}"
            print("[ospkg-e2e] PASS: update + list + install v1 (demo .tar.zst, cfg .tar.lz4)")

            # 2. Switch repo to v2 (adds kernel package, removes orphan.txt, updates cfg)
            server.publish(
                [
                    {
                        "name": "demo",
                        "version": "2.0.0",
                        "platform": "any",
                        "type": "user",
                        "files": {
                            "/usr/share/demo/ver.txt": (b"demo-v2\n", 0o644),
                        },
                    },
                    {
                        "name": "cfg",
                        "version": "2.0.0",
                        "compression": "lz4",
                        "platform": "any",
                        "type": "config",
                        "files": {
                            "/etc/cfg.conf": (b"default=v2\n", 0o644),
                        },
                    },
                    {
                        "name": kernel_pkg_name,
                        "version": "1.0.1",
                        "platform": platform,
                        "type": "kernel",
                        "files": {
                            kernel_boot_path: (kernel_bytes, 0o644),
                        },
                    },
                ]
            )

            out = _run_cmd(s1, "echo user=custom > /etc/cfg.conf && ospkg update", "M_UPD2")
            assert _extract_rc(out, "M_UPD2") == 0, f"ospkg update v2 failed:\n{out}"

            # 3. Failpoint injection at COMMIT_MID -> exit 99 -> ospkg recover -> v1 restored
            out = _run_cmd(s1, "OSPKG_TEST_FAIL_AT=COMMIT_MID ospkg upgrade demo", "M_FAIL")
            assert _extract_rc(out, "M_FAIL") == 99, f"Expected exit 99 on COMMIT_MID failpoint:\n{out}"

            out = _run_cmd(s1, "ospkg recover", "M_RECOV1")
            assert _extract_rc(out, "M_RECOV1") == 0, f"ospkg recover failed:\n{out}"
            out = _run_cmd(s1, "cat /usr/share/demo/ver.txt", "M_CHK_RECOV")
            assert "demo-v1" in out, f"Expected demo-v1 after recover:\n{out}"
            print("[ospkg-e2e] PASS: COMMIT_MID failpoint (exit 99) + ospkg recover -> v1")

            # 4. Full ospkg upgrade -> demo v2 (orphan gone), cfg local edit preserved + .ospkg.new
            out = _run_cmd(s1, "ospkg upgrade", "M_UPG")
            assert _extract_rc(out, "M_UPG") == 0, f"ospkg upgrade failed:\n{out}"

            out = _run_cmd(
                s1,
                "cat /usr/share/demo/ver.txt; "
                "test ! -e /usr/share/demo/orphan.txt && echo ORPHAN_GONE; "
                "cat /etc/cfg.conf; cat /etc/cfg.conf.ospkg.new",
                "M_CHK2",
            )
            assert "demo-v2" in out, f"Expected demo-v2:\n{out}"
            assert "ORPHAN_GONE" in out, f"Expected orphan.txt removed:\n{out}"
            assert "user=custom" in out, f"Expected local edit preserved:\n{out}"
            assert "default=v2" in out, f"Expected .ospkg.new written:\n{out}"
            print("[ospkg-e2e] PASS: upgrade v2 + orphan cleanup + config .ospkg.new protection")

            # 5. Rollback demo v2 -> v1
            out = _run_cmd(s1, "ospkg rollback demo", "M_RB")
            assert _extract_rc(out, "M_RB") == 0, f"ospkg rollback failed:\n{out}"
            out = _run_cmd(s1, "cat /usr/share/demo/ver.txt", "M_CHK_RB")
            assert "demo-v1" in out, f"Expected demo-v1 after rollback:\n{out}"
            print("[ospkg-e2e] PASS: ospkg rollback demo -> v1")

            # 6. Kernel package install on FAT32 ESP -> /boot/KERNEL.{ELF,BIN} + /boot/KERNEL.BAK + reboot_pending
            out = _run_cmd(s1, f"ospkg install {kernel_pkg_name}", "M_KERN")
            assert _extract_rc(out, "M_KERN") == 0, f"ospkg install {kernel_pkg_name} failed:\n{out}"
            out = _run_cmd(
                s1,
                "test -f /boot/KERNEL.BAK && echo BAK_OK; "
                "cat /var/lib/pkg/state/reboot_pending",
                "M_CHK_KERN",
            )
            assert "BAK_OK" in out, f"Expected /boot/KERNEL.BAK:\n{out}"
            assert boot_id_1 in out, f"Expected boot_id_1 in reboot_pending:\n{out}"
            print(f"[ospkg-e2e] PASS: {kernel_pkg_name} FAT32 atomic update + reboot_pending")

            # Clean poweroff to flush ext2/FAT32 before reboot
            _send_paced(s1, b"/bin/poweroff\n")
            time.sleep(2.0)
            assert not FATAL_RE.search(s1.text), f"Fatal kernel log in Boot 1:\n{s1.text[-1500:]}"
        finally:
            s1.stop()
            s1.close()
        tc1 = boot1_dir / "testchan.log"
        if tc1.exists():
            v2_1 = TestChanReader(tc1).finish()
            assert not v2_1.errors and v2_1.failure_class is None, f"Boot 1 testchan v2 failure: {v2_1.errors} {v2_1.failure_class}"
        fsck_ok, fsck_out = check_ext2_fsck(disk)
        assert fsck_ok, f"Boot 1 persistent ext2 fsck failed:\n{fsck_out}"
        print("[ospkg-e2e] PASS: Boot 1 offline e2fsck -fn clean")

        # ── Boot 2 (cold reboot on same writable disk image) ──────────────
        print(f"[ospkg-e2e] Boot 2: rebooting QEMU {arch} on updated disk image...")
        boot2_dir = work_dir / "boot2"
        boot2_dir.mkdir(exist_ok=True)
        s2 = _boot_session(arch, args.qemu, Path(args.firmware), disk, dtb, boot2_dir, args.timeout)
        try:
            out = _run_cmd(s2, "cat /proc/boot_id", "M_BID2")
            assert _extract_rc(out, "M_BID2") == 0
            m_uuid2 = re.search(r"[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}", out)
            assert m_uuid2, f"Expected UUID v4 in /proc/boot_id on boot 2:\n{out}"
            boot_id_2 = m_uuid2.group(0)
            assert boot_id_2 != boot_id_1, f"boot_id did not change across reboot: {boot_id_2}"
            print(f"[ospkg-e2e] PASS: /proc/boot_id (boot 2) = {boot_id_2} (!= boot 1)")

            out = _run_cmd(s2, "ospkg recover", "M_RECOV2")
            assert _extract_rc(out, "M_RECOV2") == 0, f"ospkg recover after reboot failed:\n{out}"
            out = _run_cmd(s2, "test ! -e /var/lib/pkg/state/reboot_pending && echo RP_CLEARED", "M_CHK_RP")
            assert "RP_CLEARED" in out, f"Expected reboot_pending cleared after reboot:\n{out}"
            print("[ospkg-e2e] PASS: post-reboot ospkg recover cleared reboot_pending")

            assert not FATAL_RE.search(s2.text), f"Fatal kernel log in Boot 2:\n{s2.text[-1500:]}"
        finally:
            s2.stop()
            s2.close()
        tc2 = boot2_dir / "testchan.log"
        if tc2.exists():
            v2_2 = TestChanReader(tc2).finish()
            assert not v2_2.errors and v2_2.failure_class is None, f"Boot 2 testchan v2 failure: {v2_2.errors} {v2_2.failure_class}"

        print(f"[ospkg-e2e] ALL CHECKS PASSED ({arch})")
        return 0
    finally:
        server.stop()
        if not args.keep_workdir:
            shutil.rmtree(work_dir, ignore_errors=True)


def main() -> int:
    parser = argparse.ArgumentParser(description="OS01 ospkg QEMU E2E test (AArch64 / x86_64)")
    parser.add_argument("--arch", choices=("aarch64", "x86_64"), default="aarch64")
    parser.add_argument("--qemu", default=None)
    parser.add_argument("--firmware", default=None)
    parser.add_argument("--timeout", type=float, default=DEFAULT_TIMEOUT_SECONDS)
    parser.add_argument("--keep-workdir", action="store_true")
    args = parser.parse_args()
    if args.qemu is None:
        args.qemu = ARCH_CONFIG[args.arch]["default_qemu"]
    if args.firmware is None:
        args.firmware = _default_firmware(args.arch)
    return run_e2e(args)


if __name__ == "__main__":
    raise SystemExit(main())
