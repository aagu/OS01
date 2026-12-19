#!/usr/bin/env python3
"""Prepare the two writable ospkg v2 E2E disk images from the v2 image pipeline.

Outputs under --out-dir:
  repo/                       local v2 snapshot (release.json + INDEX.v2 + objects)
  preinstalled/{meta,staging}/, preinstalled/disk.img
  uninstalled/{meta,staging}/, uninstalled/disk.img
  artifact.json               paths and metadata for the QEMU runner

The local snapshot is embedded into each image at /opt/ospkg-v2/repo.  No
network repository is required at test time.  Existing runs/ logs are never
removed.
"""

from __future__ import annotations

import argparse
import json
import shutil
import subprocess
import sys
from pathlib import Path


def _remove_path(path: Path) -> None:
    if path.is_symlink() or path.is_file():
        path.unlink()
    elif path.exists():
        shutil.rmtree(path)


def _parse_args() -> argparse.Namespace:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--os01-root", required=True, type=Path)
    ap.add_argument("--build-dir", required=True, type=Path)
    ap.add_argument("--artifact-dir", required=True, type=Path)
    ap.add_argument("--sysroot", required=True, type=Path)
    ap.add_argument("--profile", required=True)
    ap.add_argument("--arch", required=True, choices=["x86_64", "aarch64"])
    ap.add_argument("--platform", required=True)
    ap.add_argument("--abi", required=True)
    ap.add_argument("--lock", required=True, type=Path)
    ap.add_argument("--compressor", required=True, type=Path)
    ap.add_argument("--mkdisk", required=True, type=Path)
    ap.add_argument("--uefi-efi", required=True, type=Path)
    ap.add_argument("--kernel-src", required=True, type=Path)
    ap.add_argument("--esp-config", type=Path, default=None)
    ap.add_argument("--inittab-template", required=True, type=Path)
    ap.add_argument("--out-dir", required=True, type=Path)
    ap.add_argument("--preinstalled-set", default="test-ospkg-v2-preinstalled")
    ap.add_argument("--uninstalled-set", default="test-ospkg-v2-uninstalled")
    return ap.parse_args()


def _build_repo(args: argparse.Namespace, repo: Path) -> None:
    _remove_path(repo)
    cmd = [
        sys.executable,
        str(args.os01_root / "scripts" / "mk_pkg_repo.py"),
        "--format", "2",
        "--build-dir", str(args.build_dir),
        "--arch", args.arch,
        "--platform", args.platform,
        "--abi", args.abi,
        "--profile", args.profile,
        "--artifact-dir", str(args.artifact_dir),
        "--sysroot", str(args.sysroot),
        "--source-root", str(args.os01_root),
        "--recipes-dir", str(args.os01_root / "config" / "packages"),
        "--external-config", str(args.os01_root / "config" / "packages" / "external.json"),
        "--set-dir", str(args.os01_root / "config" / "image-sets"),
        "--set", args.preinstalled_set,
        "--lock", str(args.lock),
        "--compression", "zstd",
        "--compressor", str(args.compressor),
        "--snapshot", "local-ospkg-v2-e2e",
        "--channel", "local",
        "--output", str(repo),
    ]
    subprocess.run(cmd, check=True)


def _append_embedded_repo(manifest: Path, staging: Path, repo: Path) -> None:
    repo_in_image = "/opt/ospkg-v2/repo"
    staged_repo = staging / repo_in_image.lstrip("/")
    if staged_repo.exists():
        _remove_path(staged_repo)
    staged_repo.parent.mkdir(parents=True, exist_ok=True)
    shutil.copytree(repo, staged_repo)

    lines = manifest.read_text(encoding="utf-8").splitlines()
    existing_dirs = set()
    existing_dests = set()
    for line in lines:
        parts = line.split("\t")
        if len(parts) >= 2 and parts[0] == "dir":
            existing_dirs.add(parts[1])
        elif len(parts) >= 2 and parts[0] in ("file", "symlink"):
            existing_dests.add(parts[1])

    dirs = {"/opt/ospkg-v2", repo_in_image}
    files: list[tuple[str, Path]] = []
    for p in sorted(staged_repo.rglob("*")):
        rel = p.relative_to(staged_repo).as_posix()
        guest = f"{repo_in_image}/{rel}"
        if p.is_dir():
            dirs.add(guest)
        elif p.is_file():
            files.append((guest, p.resolve()))

    for d in sorted(dirs, key=lambda s: (s.count("/"), s)):
        if d not in existing_dirs:
            lines.append(f"dir\t{d}")

    for guest, src in sorted(files):
        if guest in existing_dests:
            raise RuntimeError(f"manifest already contains embedded repo path {guest}")
        row = f"file\t{guest}\t{src}\t0644"
        if len(row) >= 2048:
            raise RuntimeError(f"manifest row too long for {guest}")
        lines.append(row)

    body = "\n".join(lines) + "\n"
    manifest.write_text(body, encoding="utf-8")
    alt = manifest.parent.parent / "rootfs.manifest"
    if alt != manifest:
        alt.write_text(body, encoding="utf-8")


def _compose_case(
    args: argparse.Namespace,
    repo: Path,
    image_set: str,
    case_name: str,
    out_root: Path,
) -> Path:
    root_dir = args.os01_root
    if str(root_dir) not in sys.path:
        sys.path.insert(0, str(root_dir))
    from tools.pkg.compose import compose_repo  # noqa: E402

    case_dir = out_root / case_name
    _remove_path(case_dir)
    staging = case_dir / "staging"
    meta = case_dir / "meta"
    staging.mkdir(parents=True, exist_ok=True)
    meta.mkdir(parents=True, exist_ok=True)
    manifest = meta / "rootfs.manifest"

    if args.arch == "aarch64":
        if args.esp_config is None:
            raise RuntimeError("--esp-config is required for aarch64")
        esp_dirs = ["/EFI", "/EFI/BOOT"]
        esp_files = [
            ("/EFI/BOOT/BOOTAA64.EFI", args.uefi_efi),
            ("/kernel.elf", args.kernel_src),
            ("/config.txt", args.esp_config),
        ]
    else:
        esp_dirs = ["/EFI", "/EFI/BOOT"]
        esp_files = [
            ("/EFI/BOOT/BOOTX64.EFI", args.uefi_efi),
            ("/kernel.bin", args.kernel_src),
        ]

    compose_repo(
        repo=repo,
        image_set_dir=root_dir / "config" / "image-sets",
        image_set=image_set,
        target={
            "profile": args.profile,
            "arch": args.arch,
            "platform": args.platform,
            "abi": args.abi,
        },
        staging_dir=staging,
        out_dir=meta,
        manifest_path=manifest,
        inittab_template=args.inittab_template,
        esp_files=esp_files,
        esp_dirs=esp_dirs,
        compressor=args.compressor,
    )

    _append_embedded_repo(manifest, staging, repo)

    disk = case_dir / "disk.img"
    _remove_path(disk)
    tmp_dir = case_dir / "mkdisk-tmp"
    _remove_path(tmp_dir)
    tmp_dir.mkdir(parents=True, exist_ok=True)
    subprocess.run(
        [
            str(args.mkdisk),
            "--output", str(disk),
            "--temp-dir", str(tmp_dir),
            "--rootfs-manifest", str(manifest),
            "--esp-manifest", str(meta / "esp.manifest"),
        ],
        check=True,
    )
    return disk


def main() -> int:
    args = _parse_args()
    out = args.out_dir
    out.mkdir(parents=True, exist_ok=True)

    repo = out / "repo"
    _build_repo(args, repo)
    preinstalled = _compose_case(
        args, repo, args.preinstalled_set, "preinstalled", out
    )
    uninstalled = _compose_case(
        args, repo, args.uninstalled_set, "uninstalled", out
    )
    info = {
        "arch": args.arch,
        "profile": args.profile,
        "platform": args.platform,
        "abi": args.abi,
        "repo": str(repo),
        "preinstalled_set": args.preinstalled_set,
        "uninstalled_set": args.uninstalled_set,
        "preinstalled_image": str(preinstalled),
        "uninstalled_image": str(uninstalled),
    }
    (out / "artifact.json").write_text(
        json.dumps(info, indent=2, sort_keys=True) + "\n", encoding="utf-8"
    )
    print(
        f"[prepare-ospkg-v2-e2e] wrote {preinstalled} and {uninstalled} "
        f"({args.profile})"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
