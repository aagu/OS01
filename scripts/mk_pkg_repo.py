#!/usr/bin/env python3
"""Build a static HTTP ospkg repository (INDEX.txt + POSIX ustar .tar.gz packages)."""

import argparse
import gzip
import hashlib
import io
import os
import sys
import tarfile
from pathlib import Path


def make_pkg_tar_gz(pkginfo_text: str, files: list[tuple[str, Path, int]], out_path: Path) -> tuple[int, str]:
    """Create a deterministic POSIX ustar .tar.gz package and return (size, sha256)."""
    tar_buf = io.BytesIO()
    with tarfile.open(fileobj=tar_buf, mode="w", format=tarfile.USTAR_FORMAT) as tf:
        pi_bytes = pkginfo_text.encode("utf-8")
        ti = tarfile.TarInfo(name="PKGINFO")
        ti.size = len(pi_bytes)
        ti.mode = 0o644
        ti.uid = 0
        ti.gid = 0
        ti.mtime = 0
        tf.addfile(ti, io.BytesIO(pi_bytes))

        for dst_abs, src_path, mode in files:
            rel = dst_abs.lstrip("/")
            data = src_path.read_bytes()
            fi = tarfile.TarInfo(name=f"rootfs/{rel}")
            fi.size = len(data)
            fi.mode = mode
            fi.uid = 0
            fi.gid = 0
            fi.mtime = 0
            tf.addfile(fi, io.BytesIO(data))

    out_path.parent.mkdir(parents=True, exist_ok=True)
    raw_tar = tar_buf.getvalue()
    gz_buf = io.BytesIO()
    with gzip.GzipFile(filename="", mode="wb", fileobj=gz_buf, mtime=0) as gf:
        gf.write(raw_tar)
    gz_bytes = gz_buf.getvalue()
    out_path.write_bytes(gz_bytes)
    sha = hashlib.sha256(gz_bytes).hexdigest()
    return len(gz_bytes), sha


def build_repo(build_dir: Path, arch: str, platform: str, version: str, out_root: Path) -> None:
    arch_dir = out_root / arch
    pkg_dir = arch_dir / "packages"
    pkg_dir.mkdir(parents=True, exist_ok=True)

    user_art = build_dir / "artifacts" / "user"
    records: list[tuple[str, str, str, str, str, int, str, str, str]] = []

    def add_pkg(name: str, pkg_type: str, pkg_plat: str, deps: str, desc: str,
                files: list[tuple[str, Path, int]], reboot_req: int = 0) -> None:
        if not files or not all(src.is_file() for _, src, _ in files):
            return
        rel_fn = f"packages/{name}-{version}-{arch}.tar.gz"
        pkginfo = (
            f"pkg_format=1\n"
            f"name={name}\n"
            f"version={version}\n"
            f"arch={arch}\n"
            f"platform={pkg_plat}\n"
            f"type={pkg_type}\n"
            f"reboot_required={reboot_req}\n"
            f"deps={deps}\n"
            f"description={desc}\n"
        )
        size, sha = make_pkg_tar_gz(pkginfo, files, arch_dir / rel_fn)
        records.append((name, version, arch, pkg_plat, pkg_type, size, sha, rel_fn, deps))

    # 1. Core dynamic runtime (libc = /lib/ld.so + /lib/libc.so)
    ldso = user_art / "ldso.elf"
    libc_so = user_art / "libc.so"
    if ldso.is_file() and libc_so.is_file():
        add_pkg(
            "libc", "lib", "any", "-", "OS01 dynamic linker and C runtime",
            [("/lib/ld.so", ldso, 0o755), ("/lib/libc.so", libc_so, 0o755)],
        )

    # 2. Userland ELF binaries
    user_candidates = [
        ("ospkg", "ospkg.elf", "-", "OS01 package manager"),
        ("busybox", "busybox.elf", "-", "BusyBox multi-call binary"),
        ("dropbear", "dropbear.elf", "-", "Dropbear SSH server"),
        ("monitor", "monitor.elf", "-", "OS01 system resource monitor"),
        ("lsblk", "lsblk.elf", "libc", "List block devices"),
        ("fand", "fand.elf", "libc", "Dragon Q8B thermal fan control daemon"),
    ]
    for pkg_name, elf_name, deps, desc in user_candidates:
        elf = user_art / elf_name
        if elf.is_file():
            add_pkg(pkg_name, "user", "any", deps, desc, [(f"/bin/{pkg_name}", elf, 0o755)])

    # 3. Kernel image (/boot/KERNEL.BIN on x86_64, /boot/KERNEL.ELF on aarch64)
    if arch == "x86_64":
        kern_src = build_dir / "kernel" / "kernel.bin"
        kern_dst = "/boot/KERNEL.BIN"
    else:
        kern_src = build_dir / "artifacts" / "kernel.elf"
        if not kern_src.is_file():
            kern_src = build_dir / "kernel" / "kernel.elf"
        kern_dst = "/boot/KERNEL.ELF"
    if kern_src.is_file():
        kname = "kernel-x86_64" if arch == "x86_64" else f"kernel-{platform}"
        add_pkg(
            kname, "kernel", platform, "-", f"OS01 kernel for {platform}",
            [(kern_dst, kern_src, 0o644)],
            reboot_req=1,
        )

    # 4. UEFI bootloader (/boot/EFI/BOOT/BOOTX64.EFI or BOOTAA64.EFI)
    efi_name = "BOOTX64.EFI" if arch == "x86_64" else "BOOTAA64.EFI"
    efi_src = build_dir / "artifacts" / "uefi" / efi_name
    if not efi_src.is_file():
        efi_src = build_dir / "uefi" / efi_name
    if efi_src.is_file():
        bname = "boot-x86_64" if arch == "x86_64" else f"boot-{platform}"
        add_pkg(
            bname, "boot", platform, "-", f"OS01 UEFI bootloader for {platform}",
            [(f"/boot/EFI/BOOT/{efi_name}", efi_src, 0o644)],
            reboot_req=1,
        )

    # Write INDEX.txt (strict LF-only, 9-column TSV)
    lines = ["# name\tversion\tarch\tplatform\ttype\tsize\tsha256\tfilename\tdeps"]
    for rec in records:
        lines.append("\t".join(str(x) for x in rec))
    index_path = arch_dir / "INDEX.txt"
    index_path.write_bytes(("\n".join(lines) + "\n").encode("utf-8"))
    print(f"[mk_pkg_repo] wrote {len(records)} package(s) to {index_path}")


def main() -> int:
    ap = argparse.ArgumentParser(description="Build ospkg static HTTP repository")
    ap.add_argument("--build-dir", required=True, type=Path)
    ap.add_argument("--arch", required=True, choices=["x86_64", "aarch64"])
    ap.add_argument("--platform", required=True)
    ap.add_argument("--version", default="0.1.0")
    ap.add_argument("--output", required=True, type=Path)
    args = ap.parse_args()

    build_repo(args.build_dir, args.arch, args.platform, args.version, args.output)
    return 0


if __name__ == "__main__":
    sys.exit(main())
