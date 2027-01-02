#!/usr/bin/env python3
"""Build a static HTTP ospkg repository (INDEX.txt + POSIX ustar .tar.zst/.tar.lz4/.tar.gz packages)."""

import argparse
import gzip
import hashlib
import io
import json
import os
import shutil
import subprocess
import sys
import tarfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.pkg import _common, native, v2  # noqa: E402
from tools.pkg.v2 import FormatError, MissingOutputError  # noqa: E402


COMPRESSION_EXT = {
    "zstd": ".tar.zst",
    "lz4": ".tar.lz4",
    "gzip": ".tar.gz",
}


def _find_compressor(compressor: Path | None, build_dir: Path | None) -> Path | None:
    if compressor and compressor.is_file():
        return compressor
    if build_dir:
        cand = build_dir / "host-tools" / "ospkg-compress"
        if cand.is_file():
            return cand
    return None


def compress_tar_bytes(raw_tar: bytes, compression: str,
                       compressor: Path | None = None,
                       build_dir: Path | None = None) -> bytes:
    """Compress raw POSIX ustar bytes deterministically using zstd, lz4, or gzip."""
    if compression == "gzip":
        gz_buf = io.BytesIO()
        with gzip.GzipFile(filename="", mode="wb", fileobj=gz_buf, mtime=0) as gf:
            gf.write(raw_tar)
        return gz_buf.getvalue()

    if compression not in ("zstd", "lz4"):
        raise ValueError(f"unsupported compression: {compression}")

    helper = _find_compressor(compressor, build_dir)
    if helper is not None:
        res = subprocess.run(
            [str(helper), compression],
            input=raw_tar,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            check=False,
        )
        if res.returncode != 0:
            raise RuntimeError(
                f"{helper} {compression} failed (rc={res.returncode}): "
                f"{res.stderr.decode('utf-8', errors='replace')}"
            )
        return res.stdout

    # Fallback to system CLI if host-tools/ospkg-compress is not present
    if compression == "zstd" and shutil.which("zstd"):
        res = subprocess.run(
            ["zstd", "-q", "-c", "-3", "--check"],
            input=raw_tar,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            check=True,
        )
        return res.stdout

    if compression == "lz4" and shutil.which("lz4"):
        res = subprocess.run(
            ["lz4", "-q", "-c", "--content-checksum"],
            input=raw_tar,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            check=True,
        )
        return res.stdout

    raise RuntimeError(
        f"no {compression} compressor found (build 'make ospkg-compress' or pass --compressor)"
    )


def make_pkg_archive(pkginfo_text: str, files: list[tuple[str, Path, int]],
                     out_path: Path, compression: str = "zstd",
                     compressor: Path | None = None,
                     build_dir: Path | None = None) -> tuple[int, str]:
    """Create a deterministic compressed POSIX ustar package and return (size, sha256)."""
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
    comp_bytes = compress_tar_bytes(
        tar_buf.getvalue(), compression, compressor=compressor, build_dir=build_dir
    )
    out_path.write_bytes(comp_bytes)
    sha = hashlib.sha256(comp_bytes).hexdigest()
    return len(comp_bytes), sha


def make_pkg_tar_gz(pkginfo_text: str, files: list[tuple[str, Path, int]],
                    out_path: Path) -> tuple[int, str]:
    """Backward-compatible helper for creating a .tar.gz package."""
    return make_pkg_archive(pkginfo_text, files, out_path, compression="gzip")


def build_repo(build_dir: Path, arch: str, platform: str, version: str,
               out_root: Path, compression: str = "zstd",
               compressor: Path | None = None) -> None:
    ext = COMPRESSION_EXT[compression]
    arch_dir = out_root / arch
    pkg_dir = arch_dir / "packages"
    pkg_dir.mkdir(parents=True, exist_ok=True)

    user_art = build_dir / "artifacts" / "user"
    records: list[tuple[str, str, str, str, str, int, str, str, str]] = []

    def add_pkg(name: str, pkg_type: str, pkg_plat: str, deps: str, desc: str,
                files: list[tuple[str, Path, int]], reboot_req: int = 0) -> None:
        if not files or not all(src.is_file() for _, src, _ in files):
            return
        rel_fn = f"packages/{name}-{version}-{arch}{ext}"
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
        size, sha = make_pkg_archive(
            pkginfo, files, arch_dir / rel_fn,
            compression=compression, compressor=compressor, build_dir=build_dir,
        )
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
        ("busybox", "busybox.elf", "libc", "BusyBox multi-call binary"),
        ("dropbear", "dropbear.elf", "libc", "Dropbear SSH server"),
        ("monitor", "monitor.elf", "-", "OS01 system resource monitor"),
        ("lsblk", "lsblk.elf", "libc", "List block devices"),
        ("mount", "mount.elf", "libc", "Mount a filesystem (SYS_mount)"),
        ("umount", "umount.elf", "libc", "Unmount a filesystem (SYS_umount2)"),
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
    print(f"[mk_pkg_repo] wrote {len(records)} {compression} package(s) to {index_path}")


def _sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def _load_lock_metadata(path: Path | None, profile: str) -> dict:
    if path is None:
        return {}
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        raise MissingOutputError(f"cannot read lock {path}: {exc}") from exc
    if not isinstance(data, dict):
        raise MissingOutputError(f"unsupported lock format in {path}")
    fmt = data.get("format")
    if fmt == 3:
        targets = data.get("targets")
        if not isinstance(targets, dict) or profile not in targets:
            raise MissingOutputError(f"lock {path} has no target {profile!r}")
        packages = data.get("packages")
        if not isinstance(packages, dict):
            raise MissingOutputError(f"lock {path} missing packages map")
        meta = dict(targets[profile])
        meta["format"] = 3
        meta["packages"] = packages
        return meta
    if fmt != 2:
        raise MissingOutputError(f"unsupported lock format in {path}")
    targets = data.get("targets")
    if not isinstance(targets, dict) or profile not in targets:
        raise MissingOutputError(f"lock {path} has no target {profile!r}")
    return targets[profile]


def _external_package(
    name: str,
    desc: dict,
    *,
    target: dict[str, str],
    ctx: dict[str, Path] | None = None,
    build_dir: Path,
    compression: str,
    compressor: Path | None,
    lock_meta: dict,
) -> tuple[bytes, dict]:
    entry = desc["entry"]
    pkg_name = desc["package"]
    pkg_rev = _common.validate_packaging_revision(
        entry, name, forbid_revision=True, error_cls=MissingOutputError
    )
    version = entry.get("version")
    locked = (lock_meta.get("packages") or {}).get(pkg_name)
    stage_name = entry.get("stage", entry.get("output", name))
    stage_root = build_dir / "pkg" / "packages" / pkg_name / str(stage_name)
    if locked is not None:
        if version is None:
            version = locked.get("version")
        elif version != locked.get("version"):
            raise MissingOutputError(
                f"external package {name!r} version {version!r} does not match "
                f"lock version {locked.get('version')!r}"
            )
    upstream_rev = None
    mat_path = build_dir / "pkg" / "packages" / pkg_name / "materialize.json"
    if mat_path.is_file():
        try:
            mat_doc = json.loads(mat_path.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            mat_doc = {}
        mat_rev = mat_doc.get("revision")
        if isinstance(mat_rev, int) and not isinstance(mat_rev, bool) and mat_rev > 0:
            upstream_rev = mat_rev
    if upstream_rev is None and locked is not None:
        locked_rev = locked.get("revision")
        if isinstance(locked_rev, int) and not isinstance(locked_rev, bool) and locked_rev > 0:
            upstream_rev = locked_rev
    if upstream_rev is None and lock_meta.get("format") == 3:
        upstream_rev = 1
    if not isinstance(version, str) or not version:
        raise MissingOutputError(
            f"external package {name!r} has no version (declare it in external.json or lock)"
        )
    if not isinstance(upstream_rev, int) or isinstance(upstream_rev, bool) or upstream_rev <= 0:
        raise MissingOutputError(
            f"external package {name!r} has invalid upstream revision {upstream_rev!r}"
        )
    revision = upstream_rev + pkg_rev
    if locked is not None:
        if locked.get("publish", True) is False:
            raise MissingOutputError(
                f"external package {name!r} maps to non-publishable locked package {pkg_name!r}"
            )
        locked_outputs = locked.get("outputs") or {}
        output_meta = locked_outputs.get(str(stage_name))
        if output_meta is None:
            raise MissingOutputError(
                f"external package {name!r} stage {stage_name!r} is not a locked output of {pkg_name!r}"
            )
        domain = output_meta.get("domain", "target")
        if domain not in ("target", "noarch"):
            raise MissingOutputError(
                f"external package {name!r} selected non-target output {pkg_name}:{stage_name} (domain {domain!r})"
            )
    if not stage_root.is_dir():
        raise MissingOutputError(
            f"external package {name!r} declared output stage is missing: {stage_root}"
        )
    files: list[dict] = []
    for path in sorted(stage_root.rglob("*")):
        if not path.is_file():
            continue
        rel = path.relative_to(stage_root).as_posix()
        dest = "/" + rel
        mode = path.stat().st_mode & 0o7777
        files.append({"path": dest, "data": path.read_bytes(), "mode": mode})
    seen_paths = {f["path"] for f in files}
    overlay_specs = native.recipe_files_for_arch(entry, target["arch"])
    if overlay_specs and ctx is None:
        raise MissingOutputError(f"external package {name!r} declares overlay files without build context")
    for spec in overlay_specs:
        assert ctx is not None
        token = spec["from"]
        try:
            src = native.resolve_source_token(token, ctx)
        except native.NativeError as exc:
            raise MissingOutputError(f"external package {name!r} ({token}): {exc}") from exc
        if not src.is_file():
            raise MissingOutputError(
                f"external package {name!r} declared overlay file {token!r} is missing: {src}"
            )
        dest = spec["path"]
        if dest in seen_paths:
            raise MissingOutputError(
                f"external package {name!r} overlay file {dest!r} collides with stage output"
            )
        seen_paths.add(dest)
        files.append({"path": dest, "data": src.read_bytes(), "mode": spec["mode"]})
    if not files:
        raise MissingOutputError(
            f"external package {name!r} declared output stage is empty: {stage_root}"
        )
    pkg = {
        "name": name,
        "version": version,
        "revision": revision,
        "domain": entry.get("domain", "runtime"),
        "arch": target["arch"],
        "platform": "any",
        "abi": target["abi"],
        "type": entry.get("type", "user"),
        "reboot_required": bool(entry.get("reboot_required", False)),
        "deps": list(entry.get("depends", [])),
        "conflicts": list(entry.get("conflicts", [])),
        "replaces": list(entry.get("replaces", [])),
        "description": entry.get("description", f"{name} (external recipe output)"),
        "license": entry.get("license"),
        "protected": bool(entry.get("protected", False)),
        "test_only": bool(entry.get("test_only", False)),
        "license_files": list(entry.get("license_files", [])),
        "config_files": list(entry.get("config_files", [])),
        "instance_dirs": list(entry.get("instance_dirs", [])),
        "services": list(entry.get("services", [])),
        "startup": list(entry.get("startup", [])),
        "applets": list(entry.get("applets", [])),
    }
    links = list(entry.get("links", []))
    return v2.build_package_archive(
        pkg, files, links, compression=compression, compressor=compressor,
        build_dir=build_dir,
    )


def _native_package(
    name: str,
    recipe: dict,
    *,
    target: dict[str, str],
    ctx: dict[str, Path],
    compression: str,
    compressor: Path | None,
    build_dir: Path,
    lock_meta: dict,
) -> tuple[bytes, dict]:
    locked = (lock_meta.get("packages") or {}).get(name)
    if locked is not None:
        if recipe["version"] != locked.get("version") or recipe["revision"] != locked.get("revision"):
            raise MissingOutputError(
                f"native package {name!r} identity {recipe['version']} rev {recipe['revision']} "
                f"does not match lock {locked.get('version')} rev {locked.get('revision')}"
            )
    files: list[dict] = []
    for spec in native.recipe_files_for_arch(recipe, target["arch"]):
        token = spec["from"]
        try:
            src = native.resolve_source_token(token, ctx)
        except native.NativeError as exc:
            raise MissingOutputError(f"package {name!r} ({token}): {exc}") from exc
        if not src.is_file():
            raise MissingOutputError(
                f"package {name!r} declared output {token!r} is missing: {src}"
            )
        files.append({
            "path": spec["path"],
            "data": src.read_bytes(),
            "mode": spec["mode"],
        })
    if not files:
        raise MissingOutputError(
            f"package {name!r} has no files for architecture {target['arch']}"
        )
    links = [
        {"path": spec["path"], "target": spec["target"]}
        for spec in native.recipe_links_for_arch(recipe, target["arch"])
    ]
    pkg = native.recipe_pkginfo(recipe, target["arch"], target["abi"], target["platform"])
    return v2.build_package_archive(
        pkg, files, links, compression=compression, compressor=compressor,
        build_dir=build_dir,
    )


def _platform_boot_package(
    *,
    name: str,
    pkg_type: str,
    dst_path: str,
    src_path: Path,
    target: dict[str, str],
    version: str,
    revision: int,
    description: str,
    compression: str,
    compressor: Path | None,
    build_dir: Path,
) -> tuple[bytes, dict]:
    if not src_path.is_file():
        raise MissingOutputError(f"{pkg_type} package {name!r} source file missing: {src_path}")
    pkg = {
        "name": name,
        "version": version,
        "revision": revision,
        "domain": "runtime",
        "arch": target["arch"],
        "platform": target["platform"],
        "abi": target["abi"],
        "type": pkg_type,
        "reboot_required": True,
        "deps": [],
        "conflicts": [],
        "replaces": [],
        "description": description,
        "license": "OS01",
        "protected": False,
        "test_only": False,
        "license_files": [],
        "config_files": [],
        "instance_dirs": [],
        "services": [],
        "startup": [],
        "applets": [],
    }
    files = [{"path": dst_path, "data": src_path.read_bytes(), "mode": 0o644}]
    return v2.build_package_archive(
        pkg, files, [], compression=compression, compressor=compressor,
        build_dir=build_dir,
    )


def build_platform_boot_repo(args: argparse.Namespace) -> int:
    if not args.profile or not args.abi or args.output is None:
        raise MissingOutputError(
            "--reuse-from requires --profile, --abi and --output"
        )
    if args.kernel_file is None and args.boot_file is None:
        raise MissingOutputError(
            "--reuse-from requires at least one of --kernel-file or --boot-file"
        )
    base_repo = Path(args.reuse_from)
    base_index = base_repo / "INDEX.v2"
    base_obj_dir = base_repo / "objects" / "sha256"
    if not base_index.is_file() or not base_obj_dir.is_dir():
        raise MissingOutputError(
            f"--reuse-from base repository is incomplete: {base_repo}"
        )
    base_meta, base_records = v2.parse_index_v2(base_index.read_bytes())
    if base_meta.get("arch") != args.arch or base_meta.get("abi") != args.abi:
        raise MissingOutputError(
            f"base repo geometry ({base_meta.get('arch')}/{base_meta.get('abi')}) "
            f"does not match ({args.arch}/{args.abi})"
        )

    build_dir = Path(args.build_dir)
    target = {
        "profile": args.profile,
        "arch": args.arch,
        "platform": args.platform,
        "abi": args.abi,
    }
    snapshot = args.snapshot or base_meta.get("snapshot") or "local-v2"
    channel = args.channel or base_meta.get("channel") or "local"
    if not str(snapshot).startswith("local-"):
        raise MissingOutputError(
            f"local v2 snapshot must start with 'local-' (got {snapshot!r})"
        )
    if channel != "local":
        raise MissingOutputError("local v2 repository only supports channel=local")

    extra_names: set[str] = set()
    kname = "kernel-x86_64" if args.arch == "x86_64" else f"kernel-{args.platform}"
    bname = "boot-x86_64" if args.arch == "x86_64" else f"boot-{args.platform}"
    if args.kernel_file is not None:
        extra_names.add(kname)
    if args.boot_file is not None:
        extra_names.add(bname)

    out = Path(args.output)
    out.parent.mkdir(parents=True, exist_ok=True)
    tmp = out.parent / (out.name + ".tmp")
    if tmp.exists():
        shutil.rmtree(tmp)
    tmp.mkdir(parents=True)
    obj_dir = tmp / "objects" / "sha256"
    obj_dir.mkdir(parents=True, exist_ok=True)
    records: list[dict] = []
    try:
        for record in base_records:
            if record["name"] in extra_names:
                continue
            src_obj = base_obj_dir / record["sha256"]
            if not src_obj.is_file():
                raise MissingOutputError(f"missing base repo object: {src_obj}")
            dst_obj = obj_dir / record["sha256"]
            if not dst_obj.exists():
                try:
                    os.link(src_obj, dst_obj)
                except OSError:
                    shutil.copy2(src_obj, dst_obj)
            records.append(record)

        if args.kernel_file is not None:
            kern_dst = "/boot/KERNEL.BIN" if args.arch == "x86_64" else "/boot/KERNEL.ELF"
            archive, record = _platform_boot_package(
                name=kname,
                pkg_type="kernel",
                dst_path=kern_dst,
                src_path=Path(args.kernel_file),
                target=target,
                version=args.version,
                revision=args.kernel_revision,
                description=f"OS01 kernel for {args.platform}",
                compression=args.compression,
                compressor=args.compressor,
                build_dir=build_dir,
            )
            (obj_dir / record["sha256"]).write_bytes(archive)
            records.append(record)

        if args.boot_file is not None:
            efi_name = "BOOTX64.EFI" if args.arch == "x86_64" else "BOOTAA64.EFI"
            archive, record = _platform_boot_package(
                name=bname,
                pkg_type="boot",
                dst_path=f"/boot/EFI/BOOT/{efi_name}",
                src_path=Path(args.boot_file),
                target=target,
                version=args.version,
                revision=args.boot_revision,
                description=f"OS01 UEFI bootloader for {args.platform}",
                compression=args.compression,
                compressor=args.compressor,
                build_dir=build_dir,
            )
            (obj_dir / record["sha256"]).write_bytes(archive)
            records.append(record)

        records.sort(key=lambda r: r["name"])
        meta = {
            "format": "2",
            "snapshot": str(snapshot),
            "channel": channel,
            "target": args.profile,
            "arch": args.arch,
            "platform": args.platform,
            "abi": args.abi,
        }
        index_bytes = v2.write_index_v2(records, meta)
        (tmp / "INDEX.v2").write_bytes(index_bytes)
        v2.write_release(tmp, index_bytes=index_bytes, meta=meta)
    except Exception:
        shutil.rmtree(tmp, ignore_errors=True)
        raise

    if out.exists():
        if out.is_dir():
            shutil.rmtree(out)
        else:
            out.unlink()
    os.replace(tmp, out)
    print(
        f"[mk_pkg_repo] wrote {len(records)} v2 package(s) (reused base + "
        f"{', '.join(sorted(extra_names))}) to {out / 'INDEX.v2'}"
    )
    return 0


def build_repo_v2(args: argparse.Namespace) -> int:
    if args.reuse_from is not None:
        return build_platform_boot_repo(args)
    if not args.profile or not args.abi or (not args.image_set and not args.only_package):
        raise MissingOutputError(
            "format 2 requires --profile, --abi and --set (or --only-package) selection inputs"
        )
    build_dir = Path(args.build_dir)
    artifact_dir = Path(args.artifact_dir) if args.artifact_dir else build_dir / "artifacts" / "user"
    sysroot = Path(args.sysroot) if args.sysroot else build_dir / "sysroot"
    source_root = Path(args.source_root) if args.source_root else ROOT
    recipes_dir = Path(args.recipes_dir) if args.recipes_dir else ROOT / "config" / "packages"
    external_path = (
        Path(args.external_config)
        if args.external_config
        else ROOT / "config" / "packages" / "external.json"
    )
    set_dir = Path(args.set_dir) if args.set_dir else ROOT / "config" / "image-sets"
    target = {
        "profile": args.profile,
        "arch": args.arch,
        "platform": args.platform,
        "abi": args.abi,
    }
    lock_meta = _load_lock_metadata(Path(args.lock) if args.lock else None, args.profile)
    snapshot = args.snapshot or lock_meta.get("snapshot") or "local-v2"
    channel = args.channel or lock_meta.get("channel") or "local"
    if not str(snapshot).startswith("local-"):
        raise MissingOutputError(
            f"local v2 snapshot must start with 'local-' (got {snapshot!r})"
        )
    if channel != "local":
        raise MissingOutputError("local v2 repository only supports channel=local")

    recipes = native.load_native_recipes(recipes_dir)
    external = native.load_external_config(external_path)
    available = native.available_packages(recipes, external, args.arch)
    ctx = {
        "artifact_dir": artifact_dir,
        "sysroot": sysroot,
        "source_root": source_root,
        "build_dir": build_dir,
    }
    if args.only_package:
        if args.out_pkg_dir is None:
            raise MissingOutputError("--only-package requires --out-pkg-dir")
        pkg_name = args.only_package
        if pkg_name not in available:
            raise MissingOutputError(
                f"package {pkg_name!r} is not declared for arch {args.arch!r}"
            )
        desc = available[pkg_name]
        if desc["kind"] == "native":
            archive, record = _native_package(
                pkg_name, desc["recipe"], target=target, ctx=ctx,
                compression=args.compression,
                compressor=args.compressor, build_dir=build_dir,
                lock_meta=lock_meta,
            )
        else:
            archive, record = _external_package(
                pkg_name, desc, target=target, ctx=ctx, build_dir=build_dir,
                compression=args.compression,
                compressor=args.compressor, lock_meta=lock_meta,
            )
        out_dir = Path(args.out_pkg_dir)
        out_dir.mkdir(parents=True, exist_ok=True)
        final_path = out_dir / f"{pkg_name}.ospkg"
        tmp_path = out_dir / f".{pkg_name}.ospkg.{os.getpid()}.tmp"
        try:
            tmp_path.write_bytes(archive)
            os.replace(tmp_path, final_path)
        except Exception:
            tmp_path.unlink(missing_ok=True)
            raise
        print(
            f"[mk_pkg_repo] wrote {pkg_name} {record['version']} rev {record['revision']} "
            f"({record['size']} bytes, sha256={record['sha256'][:12]}...) to {final_path}"
        )
        return 0

    if not args.image_set:
        raise MissingOutputError("--set is required when --only-package is not given")
    if args.output is None:
        raise MissingOutputError("--output is required when --only-package is not given")
    roots = native.load_set_roots(args.image_set, set_dir)
    selected = native.select_closure(roots, available)
    out = Path(args.output)

    repack_set: set[str] | None = None
    reuse_records: dict[str, dict] = {}
    old_obj_dir = out / "objects" / "sha256"
    if args.only_repack:
        raw_names = [x.strip() for x in args.only_repack.split(",") if x.strip()]
        if not raw_names:
            raise MissingOutputError("--only-repack requires at least one package name")
        unknown = [n for n in raw_names if n not in selected]
        if unknown:
            raise MissingOutputError(
                f"--only-repack package(s) not in set {args.image_set!r}: {', '.join(unknown)}"
            )
        candidate_repack = set(raw_names)
        old_index_path = out / "INDEX.v2"
        if old_index_path.is_file() and old_obj_dir.is_dir():
            try:
                old_meta, old_recs = v2.parse_index_v2(old_index_path.read_bytes())
                meta_ok = (
                    old_meta.get("arch") == args.arch
                    and old_meta.get("platform") == args.platform
                    and old_meta.get("abi") == args.abi
                    and old_meta.get("target") == args.profile
                )
                by_name = {rec["name"]: rec for rec in old_recs}
                if meta_ok and all(
                    n in by_name and (old_obj_dir / by_name[n]["sha256"]).is_file()
                    for n in selected
                    if n not in candidate_repack
                ):
                    repack_set = candidate_repack
                    reuse_records = by_name
            except (FormatError, OSError, KeyError):
                repack_set = None
        if repack_set is None:
            print(
                "[mk_pkg_repo] incremental baseline incomplete; falling back to full build",
                file=sys.stderr,
            )

    out.parent.mkdir(parents=True, exist_ok=True)
    tmp = out.parent / (out.name + ".tmp")
    if tmp.exists():
        shutil.rmtree(tmp)
    tmp.mkdir(parents=True)
    obj_dir = tmp / "objects" / "sha256"
    obj_dir.mkdir(parents=True, exist_ok=True)
    records: list[dict] = []
    repacked_count = 0
    try:
        for name in selected:
            if repack_set is not None and name not in repack_set:
                record = reuse_records[name]
                src_obj = old_obj_dir / record["sha256"]
                dst_obj = obj_dir / record["sha256"]
                if not dst_obj.exists():
                    try:
                        os.link(src_obj, dst_obj)
                    except OSError:
                        shutil.copy2(src_obj, dst_obj)
                records.append(record)
                continue
            desc = available[name]
            if desc["kind"] == "native":
                archive, record = _native_package(
                    name, desc["recipe"], target=target, ctx=ctx,
                    compression=args.compression,
                    compressor=args.compressor, build_dir=build_dir,
                    lock_meta=lock_meta,
                )
            else:
                archive, record = _external_package(
                    name, desc, target=target, ctx=ctx, build_dir=build_dir,
                    compression=args.compression,
                    compressor=args.compressor, lock_meta=lock_meta,
                )
            (obj_dir / record["sha256"]).write_bytes(archive)
            records.append(record)
            repacked_count += 1
        meta = {
            "format": "2",
            "snapshot": str(snapshot),
            "channel": channel,
            "target": args.profile,
            "arch": args.arch,
            "platform": args.platform,
            "abi": args.abi,
        }
        index_bytes = v2.write_index_v2(records, meta)
        (tmp / "INDEX.v2").write_bytes(index_bytes)
        v2.write_release(tmp, index_bytes=index_bytes, meta=meta)
    except Exception:
        shutil.rmtree(tmp, ignore_errors=True)
        raise
    if out.exists():
        if out.is_dir():
            shutil.rmtree(out)
        else:
            out.unlink()
    os.replace(tmp, out)
    if repack_set is not None:
        print(
            f"[mk_pkg_repo] incrementally repacked {repacked_count}/{len(records)} v2 package(s) "
            f"for set {args.image_set} to {out / 'INDEX.v2'}"
        )
    else:
        print(
            f"[mk_pkg_repo] wrote {len(records)} v2 package(s) for set {args.image_set} "
            f"to {out / 'INDEX.v2'}"
        )
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="Build ospkg static HTTP repository")
    ap.add_argument("--build-dir", required=True, type=Path)
    ap.add_argument("--arch", required=True, choices=["x86_64", "aarch64"])
    ap.add_argument("--platform", required=True)
    ap.add_argument("--version", default="0.1.0")
    ap.add_argument("--compression", default="zstd", choices=["zstd", "lz4", "gzip"])
    ap.add_argument("--compressor", default=None, type=Path,
                    help="Path to host ospkg-compress binary")
    ap.add_argument("--output", default=None, type=Path)
    ap.add_argument("--format", type=int, default=1, choices=[1, 2])
    ap.add_argument("--profile", default=None)
    ap.add_argument("--abi", default=None)
    ap.add_argument("--artifact-dir", type=Path, default=None)
    ap.add_argument("--sysroot", type=Path, default=None)
    ap.add_argument("--source-root", type=Path, default=None)
    ap.add_argument("--recipes-dir", type=Path, default=None)
    ap.add_argument("--external-config", type=Path, default=None)
    ap.add_argument("--set-dir", type=Path, default=None)
    ap.add_argument("--set", dest="image_set", default=None)
    ap.add_argument("--lock", type=Path, default=None)
    ap.add_argument("--snapshot", default=None)
    ap.add_argument("--channel", default=None)
    ap.add_argument("--only-package", default=None)
    ap.add_argument("--out-pkg-dir", type=Path, default=None)
    ap.add_argument(
        "--only-repack",
        default=None,
        help="Comma-separated package names to incrementally repack against existing --output INDEX.v2",
    )
    ap.add_argument(
        "--reuse-from",
        default=None,
        type=Path,
        help="Reuse all packages from an existing v2 repo directory and add platform kernel/boot packages",
    )
    ap.add_argument(
        "--kernel-file",
        default=None,
        type=Path,
        help="Kernel image to pack as kernel-<platform> with --reuse-from",
    )
    ap.add_argument(
        "--boot-file",
        default=None,
        type=Path,
        help="UEFI bootloader image to pack as boot-<platform> with --reuse-from",
    )
    ap.add_argument(
        "--kernel-revision",
        default=1,
        type=int,
        help="Revision for kernel-<platform> when using --reuse-from (default: 1)",
    )
    ap.add_argument(
        "--boot-revision",
        default=1,
        type=int,
        help="Revision for boot-<platform> when using --reuse-from (default: 1)",
    )
    args = ap.parse_args()

    if args.format == 2:
        try:
            return build_repo_v2(args)
        except (MissingOutputError, native.NativeError, FormatError, OSError, ValueError) as exc:
            print(f"[mk_pkg_repo] ERROR: {exc}", file=sys.stderr)
            return 1

    build_repo(
        args.build_dir, args.arch, args.platform, args.version, args.output,
        compression=args.compression, compressor=args.compressor,
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
