#!/usr/bin/env python3
"""Compose a runtime image from a local ospkg v2 snapshot into an empty tree.

Inputs are a local v2 repository (release.json + INDEX.v2 + objects/sha256),
an image set (roots and test-variant flags), and target identity.  The
compositor resolves the dependency closure, verifies every package archive
identity/manifest/payload, enforces ownership and path rules from design §6/§7,
validates ELF/script/service/license closures, and emits:

  <staging>/...                         simulated installed rootfs tree
  <out>/installed.db, files/*.list      initial package database generation
  <out>/system.list                     system-managed files (inittab, links)
  <out>/rootfs.manifest                 mkdisk input (dir/file/symlink rows)
  <out>/esp.manifest                    mkdisk ESP input (dir/file rows)
  <out>/file-table.tsv                  combined expected path/ownership table
  <out>/meta/{commands,config-baselines,directories,instance-data,licenses,reserved}.tsv
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import posixpath
import struct
import sys
from pathlib import Path
from typing import Any, Iterable

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.pkg import v2  # noqa: E402
from tools.pkg.v2 import V2Error  # noqa: E402


class ComposeError(RuntimeError):
    pass


STARTUP_ACTIONS = {"sysinit", "wait", "once", "respawn", "askfirst"}
DEFAULT_INITTAB_HEADER = (
    "# OS01 /etc/inittab\n"
    "# Format: id:action:process\n"
    "# Actions: sysinit, wait, once, respawn, askfirst\n"
    "\n"
)
ELF_MAGICS = b"\x7fELF"
ELF_MACHINES = {"x86_64": 62, "aarch64": 183}
MANAGER_RESERVED_PREFIX = "/var/lib/pkg/"
FAT_INVALID_CHARS = set('<>:"|?*')


def _sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _write_tsv(path: Path, header: str, rows: Iterable[str]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    body = header
    for row in rows:
        body += row + "\n"
    path.write_bytes(body.encode("utf-8"))


# ── image set / selection ──────────────────────────────────────────────────

def load_image_set(name: str, set_dir: Path) -> dict[str, Any]:
    path = Path(set_dir) / f"{name}.json"
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        raise ComposeError(f"cannot read image set {path}: {exc}") from exc
    if not isinstance(data, dict):
        raise ComposeError(f"image set {path} must be an object")
    roots = data.get("roots")
    if not isinstance(roots, list) or not roots or any(not isinstance(r, str) or not r for r in roots):
        raise ComposeError(f"image set {name!r} must declare a non-empty roots list")
    if len(set(roots)) != len(roots):
        raise ComposeError(f"image set {name!r} has duplicate roots")
    data.setdefault("require_init", True)
    data.setdefault("allow_test_payload", False)
    data.setdefault("command_providers", {})
    if not isinstance(data["require_init"], bool):
        raise ComposeError(f"image set {name!r}: require_init must be boolean")
    if not isinstance(data["allow_test_payload"], bool):
        raise ComposeError(f"image set {name!r}: allow_test_payload must be boolean")
    if not isinstance(data["command_providers"], dict):
        raise ComposeError(f"image set {name!r}: command_providers must be an object")
    return data


def _candidate_matches(record: dict[str, Any], target: dict[str, str]) -> bool:
    arch = record["arch"]
    abi = record["abi"]
    platform = record["platform"]
    if arch not in (target["arch"], "any"):
        return False
    if abi not in (target["abi"], "any"):
        return False
    if platform not in (target["platform"], "any"):
        return False
    return True


def _select_candidate(
    name: str,
    records: list[dict[str, Any]],
    target: dict[str, str],
    *,
    context: str,
) -> dict[str, Any]:
    matches = [r for r in records if r["name"] == name and _candidate_matches(r, target)]
    if not matches:
        any_name = [r for r in records if r["name"] == name]
        if any_name:
            detail = ", ".join(
                f"{r['arch']}/{r['platform']}/{r['abi']}" for r in any_name
            )
            raise ComposeError(
                f"{context}: package {name!r} has no candidate compatible with "
                f"{target['arch']}/{target['platform']}/{target['abi']} (available: {detail})"
            )
        raise ComposeError(f"{context}: package {name!r} is not in INDEX.v2")

    def exact_score(rec: dict[str, Any]) -> tuple[int, int, int]:
        return (
            1 if rec["arch"] == target["arch"] else 0,
            1 if rec["platform"] == target["platform"] else 0,
            1 if rec["abi"] == target["abi"] else 0,
        )

    best = max(exact_score(r) for r in matches)
    top = [r for r in matches if exact_score(r) == best]
    if len(top) > 1:
        versions = ", ".join(sorted({f"{r['name']} {r['version']} rev {r['revision']}" for r in top}))
        raise ComposeError(f"{context}: ambiguous package candidates for {name!r}: {versions}")
    return top[0]


def select_packages(
    records: list[dict[str, Any]],
    image_set: dict[str, Any],
    target: dict[str, str],
) -> tuple[list[dict[str, Any]], list[str]]:
    roots = list(image_set["roots"])
    selected: dict[str, dict[str, Any]] = {}
    order: list[str] = []
    visiting: set[str] = set()

    def visit(name: str, stack: list[str]) -> None:
        if name in selected:
            return
        if name in visiting:
            cycle = " -> ".join(stack + [name])
            raise ComposeError(f"dependency cycle detected: {cycle}")
        visiting.add(name)
        rec = _select_candidate(name, records, target, context="dependency resolution")
        if rec["domain"] != "runtime":
            raise ComposeError(
                f"package {name!r} belongs to domain {rec['domain']!r} and cannot be "
                f"installed into a runtime image (host/tool/sdk packages are rejected)"
            )
        deps_tokens = [] if rec["deps"] == "-" else rec["deps"].split(",")
        for token in deps_tokens:
            dep_name, op, wanted = v2.parse_dep_token(token)
            dep_rec = _select_candidate(
                dep_name, records, target, context=f"dependency of {name}"
            )
            if dep_rec["domain"] != "runtime":
                raise ComposeError(
                    f"dependency {dep_name!r} of {name!r} belongs to non-runtime domain "
                    f"{dep_rec['domain']!r}"
                )
            if not v2.dep_satisfied(dep_rec["version"], op, wanted):
                raise ComposeError(
                    f"package {name!r} requires {dep_name}{op or ''}{wanted or ''}, "
                    f"but INDEX.v2 provides {dep_rec['version']}"
                )
            visit(dep_name, stack + [name])
        visiting.remove(name)
        selected[name] = rec
        order.append(name)

    for root in roots:
        visit(root, [])

    for name in order:
        rec = selected[name]
        tokens = [] if rec["conflicts"] == "-" else rec["conflicts"].split(",")
        for token in tokens:
            other, op, wanted = v2.parse_dep_token(token)
            if other in selected and v2.dep_satisfied(selected[other]["version"], op, wanted):
                raise ComposeError(
                    f"package {name!r} conflicts with selected package {other!r} "
                    f"({selected[other]['version']})"
                )
    return [selected[name] for name in order], roots


# ── ELF / script / service validation ──────────────────────────────────────

def _parse_elf(data: bytes, path: str, expected_arch: str,
               *, allow_relocatable: bool = False) -> list[str]:
    """Validate an ELF64 little-endian file and return DT_NEEDED paths."""
    if len(data) < 64:
        raise ComposeError(f"{path}: truncated ELF header")
    if data[:4] != ELF_MAGICS:
        raise ComposeError(f"{path}: bad ELF magic")
    if data[4] != 2 or data[5] != 1:
        raise ComposeError(f"{path}: only ELF64 little-endian is supported")
    (e_type, e_machine) = struct.unpack_from("<HH", data, 16)
    expected = ELF_MACHINES[expected_arch]
    if e_machine != expected:
        raise ComposeError(
            f"{path}: ELF machine {e_machine} does not match target {expected_arch} ({expected})"
        )
    if e_type not in (2, 3):
        if allow_relocatable and e_type == 1:
            return []
        raise ComposeError(f"{path}: ELF type {e_type} is not executable/ET_DYN")
    (e_phoff,) = struct.unpack_from("<Q", data, 32)
    (e_phentsize, e_phnum) = struct.unpack_from("<HH", data, 54)
    if e_phnum:
        if e_phentsize < 56:
            raise ComposeError(f"{path}: invalid ELF program header size")
        end = e_phoff + e_phentsize * e_phnum
        if e_phoff > len(data) or end > len(data):
            raise ComposeError(f"{path}: ELF program headers extend past end of file")
    loads: list[tuple[int, int, int]] = []
    dyn_off = dyn_size = None
    for i in range(e_phnum):
        off = e_phoff + i * e_phentsize
        (p_type, _p_flags, p_offset, p_vaddr, _p_paddr, p_filesz,
         _p_memsz, _p_align) = struct.unpack_from("<IIQQQQQQ", data, off)
        if p_type == 1:  # PT_LOAD
            if p_offset + p_filesz > len(data):
                raise ComposeError(f"{path}: ELF PT_LOAD extends past end of file")
            loads.append((p_vaddr, p_offset, p_filesz))
        elif p_type == 2:  # PT_DYNAMIC
            if p_offset + p_filesz > len(data):
                raise ComposeError(f"{path}: ELF PT_DYNAMIC extends past end of file")
            dyn_off, dyn_size = p_offset, p_filesz
    if dyn_off is None:
        return []

    def vaddr_to_off(addr: int) -> int | None:
        for vaddr, offset, size in loads:
            if vaddr <= addr < vaddr + size:
                return offset + (addr - vaddr)
        return None

    strtab_addr = None
    needed_offsets: list[int] = []
    pos = dyn_off
    while pos + 16 <= dyn_off + dyn_size:
        tag, val = struct.unpack_from("<qQ", data, pos)
        pos += 16
        if tag == 0:
            break
        if tag == 5:
            strtab_addr = val
        elif tag == 1:
            needed_offsets.append(val)
    if not needed_offsets:
        return []
    if strtab_addr is None:
        raise ComposeError(f"{path}: ELF DT_NEEDED without DT_STRTAB")
    strtab_off = vaddr_to_off(strtab_addr)
    if strtab_off is None:
        raise ComposeError(f"{path}: ELF DT_STRTAB address is not mapped")
    needed: list[str] = []
    for noff in needed_offsets:
        start = strtab_off + noff
        if start >= len(data):
            raise ComposeError(f"{path}: ELF DT_NEEDED string out of bounds")
        end = data.find(b"\x00", start)
        if end < 0:
            raise ComposeError(f"{path}: unterminated ELF DT_NEEDED string")
        try:
            value = data[start:end].decode("utf-8")
        except UnicodeDecodeError as exc:
            raise ComposeError(f"{path}: invalid DT_NEEDED string: {exc}") from exc
        if not value.startswith("/"):
            raise ComposeError(f"{path}: DT_NEEDED entry {value!r} must be an absolute path")
        needed.append(value)
    return needed


# ── ESP / FAT validation ───────────────────────────────────────────────────

def _fat_component_short(component: str) -> str:
    comp = component.rstrip(" .")
    if not comp:
        raise ComposeError(f"invalid FAT component {component!r}")
    if any(ord(c) < 0x20 or c in FAT_INVALID_CHARS for c in comp):
        raise ComposeError(f"invalid character in FAT name {component!r}")
    upper = comp.upper()
    if "." in upper:
        base, ext = upper.split(".", 1)
        ext = ext.replace(".", "")
    else:
        base, ext = upper, ""
    valid_83 = set("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789$%'-_@~`!(){}^#&")
    fits = (
        base
        and len(base) <= 8
        and len(ext) <= 3
        and all(c in valid_83 for c in base)
        and all(c in valid_83 for c in ext)
        and " " not in upper
        and "." not in base
    )
    if fits:
        return f"{base}.{ext}" if ext else base
    clean = "".join(c for c in base if c in valid_83) or "X"
    clean_ext = "".join(c for c in ext if c in valid_83)[:3]
    short_base = clean[:6] + "~1"
    return f"{short_base}.{clean_ext}" if clean_ext else short_base


def _fat_path_aliases(path: str) -> tuple[str, tuple[tuple[str, str], ...]]:
    parts = [p for p in path.split("/") if p]
    if not parts:
        raise ComposeError(f"empty ESP path {path!r}")
    long_parts: list[str] = []
    short_parts: list[tuple[str, str]] = []
    for comp in parts:
        if comp in (".", ".."):
            raise ComposeError(f"non-canonical ESP path {path!r}")
        stripped = comp.rstrip(" .")
        if not stripped:
            raise ComposeError(f"empty FAT component in {path!r}")
        if any(ord(c) < 0x20 or c in FAT_INVALID_CHARS for c in stripped):
            raise ComposeError(f"invalid FAT character in {path!r}")
        long_parts.append(stripped.upper())
        short_parts.append((comp, _fat_component_short(comp)))
    return "/" + "/".join(long_parts), tuple(short_parts)


def validate_esp_entries(
    files: list[tuple[str, Path | str]],
    dirs: list[str] | None = None,
) -> list[dict[str, str]]:
    dirs = list(dirs or [])
    file_entries: list[tuple[str, Path, str]] = []
    all_dirs: set[str] = {"/"}
    for d in dirs:
        path = v2.validate_abs_path(d, "ESP directory")
        all_dirs.add(path)
        parent = posixpath.dirname(path)
        while parent and parent != "/":
            all_dirs.add(parent)
            parent = posixpath.dirname(parent)
    for dest, src in files:
        path = v2.validate_abs_path(dest, "ESP file destination")
        src_path = Path(src)
        if not src_path.is_file():
            raise ComposeError(f"missing ESP input file {src_path} for {path}")
        file_entries.append((path, src_path, str(src_path.resolve())))
        parent = posixpath.dirname(path)
        while parent and parent != "/":
            all_dirs.add(parent)
            parent = posixpath.dirname(parent)
    file_paths = {p for p, _, _ in file_entries}
    for p in file_paths:
        if p in all_dirs:
            raise ComposeError(f"ESP path {p} is both a file and a directory")
    long_seen: dict[str, str] = {}
    for path in sorted((all_dirs - {"/"}) | file_paths):
        long_key, _ = _fat_path_aliases(path)
        if long_key in long_seen and long_seen[long_key] != path:
            raise ComposeError(
                f"FAT alias conflict: {long_seen[long_key]!r} and {path!r} "
                f"both normalize to {long_key!r}"
            )
        long_seen[long_key] = path
    alias_maps: dict[str, dict[str, str]] = {}

    def check_short(path: str) -> None:
        _, short_parts = _fat_path_aliases(path)
        parent = "/"
        for original, short in short_parts:
            bucket = alias_maps.setdefault(parent, {})
            if short in bucket and bucket[short] != original:
                raise ComposeError(
                    f"FAT alias conflict in {parent}: {bucket[short]!r} and "
                    f"{original!r} share short name {short!r} (path {path})"
                )
            bucket[short] = original
            parent = parent.rstrip("/") + "/" + original

    for path in sorted((all_dirs - {"/"}) | file_paths):
        check_short(path)
    entries = [{"kind": "dir", "path": p} for p in sorted(all_dirs - {"/"}, key=lambda p: (p.count("/"), p))]
    entries.extend(
        {"kind": "file", "path": p, "src": src_abs}
        for p, _src_path, src_abs in sorted(file_entries, key=lambda item: item[0])
    )
    return entries


# ── inittab / staging / DB ─────────────────────────────────────────────────

def _inittab_header(template: Path | None) -> bytes:
    if template is None:
        return DEFAULT_INITTAB_HEADER.encode("utf-8")
    try:
        raw = template.read_bytes()
    except OSError as exc:
        raise ComposeError(f"cannot read inittab template {template}: {exc}") from exc
    if b"\x00" in raw or b"\r" in raw:
        raise ComposeError(f"inittab template {template} must be LF-only without NUL")
    text = raw.decode("utf-8")
    header_lines: list[str] = []
    for line in text.splitlines():
        if line == "" or line.startswith("#"):
            header_lines.append(line)
            continue
        break
    if not header_lines:
        return DEFAULT_INITTAB_HEADER.encode("utf-8")
    header = "\n".join(header_lines) + "\n"
    return header.encode("utf-8")


def _ensure_empty_dir(path: Path, what: str) -> None:
    if path.is_symlink() or (path.exists() and not path.is_dir()):
        raise ComposeError(f"{what} {path} exists and is not a directory")
    if path.exists() and any(path.iterdir()):
        raise ComposeError(f"{what} {path} is not empty (stale/residual staging is refused)")
    path.mkdir(parents=True, exist_ok=True)


def _write_staging_file(staging: Path, abs_path: str, data: bytes, mode: int) -> Path:
    dest = staging / abs_path.lstrip("/")
    dest.parent.mkdir(parents=True, exist_ok=True)
    dest.write_bytes(data)
    os.chmod(dest, mode & 0o7777)
    return dest


def compose_repo(
    *,
    repo: Path | str,
    image_set_dir: Path | str,
    image_set: str,
    target: dict[str, str],
    staging_dir: Path | str,
    out_dir: Path | str,
    manifest_path: Path | str | None = None,
    inittab_template: Path | str | None = None,
    esp_files: list[tuple[str, Path | str]] | None = None,
    esp_dirs: list[str] | None = None,
    compressor: Path | str | None = None,
) -> dict[str, Any]:
    repo = Path(repo)
    staging = Path(staging_dir)
    out = Path(out_dir)
    manifest_path = Path(manifest_path) if manifest_path else out / "rootfs.manifest"
    target = {
        "profile": target["profile"],
        "arch": target["arch"],
        "platform": target["platform"],
        "abi": target["abi"],
    }
    _ensure_empty_dir(staging, "staging directory")
    _ensure_empty_dir(out, "output directory")

    release = v2.read_release(repo)
    if release["target"] != target["profile"]:
        raise ComposeError(
            f"release target {release['target']!r} does not match expected {target['profile']!r}"
        )
    for key in ("arch", "platform", "abi"):
        if release[key] != target[key]:
            raise ComposeError(
                f"release {key} {release[key]!r} does not match expected {target[key]!r}"
            )
    index_path = repo / release["index"]
    try:
        index_bytes = index_path.read_bytes()
    except OSError as exc:
        raise ComposeError(f"cannot read INDEX.v2 {index_path}: {exc}") from exc
    if _sha256(index_bytes) != release["index_sha256"]:
        raise ComposeError("INDEX.v2 digest does not match release.json index_sha256")
    index_meta, records = v2.parse_index_v2(index_bytes)
    for key in ("channel", "snapshot", "target", "arch", "platform", "abi"):
        if index_meta.get(key) != str(release[key]):
            raise ComposeError(
                f"INDEX.v2 metadata {key}={index_meta.get(key)!r} does not match "
                f"release.json {release[key]!r}"
            )
    if index_meta.get("format") != "2":
        raise ComposeError("INDEX.v2 format must be 2")

    set_data = load_image_set(image_set, Path(image_set_dir))
    selected_records, roots = select_packages(records, set_data, target)
    allow_test = bool(set_data["allow_test_payload"])

    pkg_data: dict[str, dict[str, Any]] = {}
    ordered_names = [r["name"] for r in selected_records]
    all_pkg_files: dict[str, tuple[str, dict[str, Any]]] = {}
    all_pkg_links: dict[str, tuple[str, dict[str, Any]]] = {}
    config_paths: dict[str, tuple[str, str]] = {}
    instance_registry: dict[str, set[str]] = {}
    package_policies: dict[str, dict[str, Any]] = {}
    pending_errors: list[str] = []
    for rec in selected_records:
        name = rec["name"]
        obj_path = repo / rec["filename"]
        try:
            obj_bytes = obj_path.read_bytes()
        except OSError as exc:
            raise ComposeError(f"package {name!r} object missing: {obj_path}") from exc
        try:
            parsed = v2.verify_package_object(
                obj_bytes, rec, compressor=Path(compressor) if compressor else None
            )
        except V2Error as exc:
            raise ComposeError(str(exc)) from exc
        pkginfo = parsed["pkginfo"]
        if pkginfo["test_only"] == "1" and not allow_test:
            raise ComposeError(
                f"package {name!r} is declared test_only and is not allowed in this image set"
            )
        own_files = {e["path"]: e for e in parsed["files"]}
        own_links = {e["path"]: e for e in parsed["links"]}
        for p in list(own_files) + list(own_links):
            if p.startswith(MANAGER_RESERVED_PREFIX) or p == "/var/lib/pkg":
                raise ComposeError(
                    f"package {name!r} writes into manager reserved area: {p}"
                )
        for lic_path in ([] if pkginfo["license_files"] == "-" else pkginfo["license_files"].split(",")):
            if lic_path not in own_files:
                raise ComposeError(
                    f"package {name!r} declares license file {lic_path} that is not in its manifest"
                )
        for cfg in ([] if pkginfo["config_files"] == "-" else pkginfo["config_files"].split(",")):
            if cfg not in own_files:
                raise ComposeError(
                    f"package {name!r} declares config file {cfg} that is not in its manifest"
                )
            config_paths[cfg] = (name, own_files[cfg]["sha256"])
        for inst in ([] if pkginfo["instance_dirs"] == "-" else pkginfo["instance_dirs"].split(",")):
            instance_registry.setdefault(inst, set()).add(name)
        services = []
        for raw in ([] if pkginfo["services"] == "-" else pkginfo["services"].split(",")):
            if "=" not in raw:
                raise ComposeError(f"package {name!r}: malformed service {raw!r}")
            sname, sexec = raw.split("=", 1)
            if not sname or not sexec.startswith("/"):
                raise ComposeError(f"package {name!r}: malformed service {raw!r}")
            services.append((sname, sexec))
        startup = []
        for raw in ([] if pkginfo["startup"] == "-" else pkginfo["startup"].split(",")):
            parts = raw.split(":", 2)
            if len(parts) != 3 or not parts[0] or parts[1] not in STARTUP_ACTIONS or not parts[2]:
                raise ComposeError(f"package {name!r}: malformed startup declaration {raw!r}")
            startup.append((parts[0], parts[1], parts[2]))
        applets = [] if pkginfo["applets"] == "-" else pkginfo["applets"].split(",")
        package_policies[name] = {
            "services": services,
            "startup": startup,
            "applets": applets,
            "protected": pkginfo["protected"] == "1",
            "license": pkginfo["license"],
            "license_files": [] if pkginfo["license_files"] == "-" else pkginfo["license_files"].split(","),
            "config_files": [] if pkginfo["config_files"] == "-" else pkginfo["config_files"].split(","),
            "instance_dirs": [] if pkginfo["instance_dirs"] == "-" else pkginfo["instance_dirs"].split(","),
            "type": pkginfo["type"],
        }
        for path in sorted(own_files):
            if path in all_pkg_files:
                other = all_pkg_files[path][0]
                raise ComposeError(f"duplicate path {path}: owned by {other} and {name}")
            if path in all_pkg_links:
                other = all_pkg_links[path][0]
                raise ComposeError(f"duplicate path {path}: owned by {other} and {name}")
            all_pkg_files[path] = (name, own_files[path])
        for path in sorted(own_links):
            if path in all_pkg_files:
                other = all_pkg_files[path][0]
                raise ComposeError(f"duplicate path {path}: owned by {other} and {name}")
            if path in all_pkg_links:
                other = all_pkg_links[path][0]
                raise ComposeError(f"duplicate path {path}: owned by {other} and {name}")
            all_pkg_links[path] = (name, own_links[path])
        needed_elf: list[tuple[str, list[str]]] = []
        scripts: list[tuple[str, str]] = []
        for path, entry in sorted(own_files.items()):
            data = entry["data"]
            mode = entry["mode"]
            is_exec = bool(mode & 0o111)
            if data.startswith(ELF_MAGICS):
                try:
                    needed = _parse_elf(
                        data, f"{name}:{path}", target["arch"],
                        allow_relocatable=not is_exec,
                    )
                except ComposeError as exc:
                    if not allow_test:
                        pending_errors.append(str(exc))
                    needed = []
                if needed:
                    needed_elf.append((path, needed))
            elif is_exec:
                if data.startswith(b"#!"):
                    first = data.split(b"\n", 1)[0][2:].strip().decode("utf-8", "replace")
                    tokens = first.split()
                    interp = tokens[0] if tokens else ""
                    if not interp.startswith("/"):
                        raise ComposeError(
                            f"package {name!r} script {path} has invalid shebang {first!r}"
                        )
                    scripts.append((path, interp))
                elif not allow_test:
                    pending_errors.append(
                        f"package {name!r} executable {path} is neither ELF nor a #! script"
                    )
        parsed["needed_elf"] = needed_elf
        parsed["scripts"] = scripts
        pkg_data[name] = parsed

    if pending_errors:
        raise ComposeError(pending_errors[0])

    gen_links: dict[str, dict[str, str]] = {}
    command_rows: list[tuple[str, str, str, str]] = []
    applet_provider: dict[str, str] = {}
    providers_cfg = set_data.get("command_providers") or {}
    for name in ordered_names:
        pol = package_policies[name]
        for applet in pol["applets"]:
            link_path = f"/bin/{applet}"
            if link_path in applet_provider and applet_provider[link_path] != name:
                explicit = providers_cfg.get(link_path)
                if explicit not in (name, applet_provider[link_path]):
                    raise ComposeError(
                        f"ambiguous command provider for {link_path}: "
                        f"{applet_provider[link_path]} and {name}"
                    )
                if explicit is None:
                    raise ComposeError(
                        f"ambiguous command provider for {link_path}: "
                        f"{applet_provider[link_path]} and {name}"
                    )
            applet_provider[link_path] = name
    provider_targets: dict[str, str] = {}
    for name in ordered_names:
        pol = package_policies[name]
        if not pol["applets"]:
            continue
        candidates = [
            p for p, (owner, _e) in all_pkg_files.items()
            if owner == name and p.startswith("/bin/")
        ]
        preferred = f"/bin/{name}"
        if preferred in candidates:
            provider_targets[name] = preferred
        elif len(candidates) == 1:
            provider_targets[name] = candidates[0]
        else:
            raise ComposeError(
                f"package {name!r} declares applets but has no unambiguous /bin target"
            )
    for link_path, provider in sorted(applet_provider.items()):
        explicit = providers_cfg.get(link_path)
        if explicit:
            if explicit not in provider_targets:
                raise ComposeError(
                    f"image set command provider {explicit!r} for {link_path} has no applets"
                )
            provider = explicit
        if link_path in all_pkg_files:
            owner = all_pkg_files[link_path][0]
            command_rows.append(("shadowed", link_path, owner, provider))
            continue
        if link_path in all_pkg_links or link_path in gen_links:
            other = (all_pkg_links.get(link_path) or (None,))[0] or "system"
            raise ComposeError(f"duplicate command link path {link_path}: {other} and system")
        target_abs = provider_targets[provider]
        target_rel = posixpath.relpath(target_abs, posixpath.dirname(link_path))
        if target_rel.startswith("/") or not target_rel:
            raise ComposeError(f"generated link {link_path} has invalid target {target_rel!r}")
        gen_links[link_path] = {
            "target": target_rel,
            "provider": provider,
            "target_abs": target_abs,
        }
        command_rows.append(("generated", link_path, provider, target_abs))

    all_paths = set(all_pkg_files) | set(all_pkg_links) | set(gen_links)
    for path in sorted(all_paths):
        parent = posixpath.dirname(path)
        while parent and parent != "/":
            if parent in all_pkg_files:
                raise ComposeError(
                    f"path {parent} is a file but used as a directory for {path}"
                )
            if parent in all_pkg_links:
                owner = all_pkg_links[parent][0]
                child_owner = (
                    all_pkg_files[path][0] if path in all_pkg_files
                    else all_pkg_links[path][0] if path in all_pkg_links
                    else "system"
                )
                raise ComposeError(
                    f"parent path {parent} (owned by {owner}) is a symlink "
                    f"for {path} (owned by {child_owner})"
                )
            if parent in gen_links:
                raise ComposeError(
                    f"parent path {parent} (generated symlink) conflicts with {path}"
                )
            parent = posixpath.dirname(parent)
    resolved_links: dict[str, str] = {}
    for path, (_owner, entry) in all_pkg_links.items():
        target = entry["target"]
        resolved = posixpath.normpath(posixpath.join(posixpath.dirname(path), target))
        if not resolved.startswith("/") or resolved == "/" or resolved.startswith("/.."):
            raise ComposeError(f"symlink {path} target {target!r} escapes the image root")
        resolved_links[path] = resolved
    for path, info in gen_links.items():
        resolved = posixpath.normpath(posixpath.join(posixpath.dirname(path), info["target"]))
        resolved_links[path] = resolved

    dirs: set[str] = {"/home", "/opt", "/opt/test", "/etc/dropbear", "/var", "/var/lib", "/var/lib/pkg", "/var/lib/pkg/files"}
    for path in all_paths:
        parent = posixpath.dirname(path)
        while parent and parent != "/":
            dirs.add(parent)
            parent = posixpath.dirname(parent)
    for path in dirs:
        if path in all_paths:
            raise ComposeError(f"path {path} is both a directory and a file/symlink")

    known_nodes = all_paths | dirs
    for path, resolved in sorted(resolved_links.items()):
        if resolved not in known_nodes:
            raise ComposeError(
                f"symlink {path} target resolves to missing path {resolved}"
            )

    if set_data["require_init"] and "/bin/init" not in all_pkg_files:
        raise ComposeError(
            "image set requires /bin/init but no selected package provides it "
            "(non-init test variants must use a separate test-* set with require_init=false)"
        )

    for name in ordered_names:
        parsed = pkg_data[name]
        for path, interp in parsed["scripts"]:
            if interp not in all_paths:
                raise ComposeError(
                    f"package {name!r} script {path} references missing interpreter {interp}"
                )
        for path, needed_libs in parsed["needed_elf"]:
            for lib in needed_libs:
                if lib not in all_pkg_files:
                    raise ComposeError(
                        f"package {name!r} ELF {path} needs shared library {lib} "
                        f"not provided by the selected package closure"
                    )

    startup_entries: list[tuple[str, str, str, str]] = []
    seen_ids: set[str] = set()
    seen_ttys: set[str] = set()
    for name in ordered_names:
        for sname, sexec in package_policies[name]["services"]:
            cmd = sexec.split()[0]
            if cmd not in all_paths:
                raise ComposeError(
                    f"package {name!r} service {sname!r} command {cmd} does not exist "
                    f"in the selected package closure"
                )
        for sid, action, command in package_policies[name]["startup"]:
            if sid in seen_ids:
                raise ComposeError(f"duplicate startup id {sid!r} (package {name!r})")
            seen_ids.add(sid)
            if sid.startswith("tty"):
                if sid in seen_ttys:
                    raise ComposeError(f"duplicate tty startup id {sid!r}")
                seen_ttys.add(sid)
            cmd = command.split()[0]
            if not cmd.startswith("/"):
                raise ComposeError(
                    f"package {name!r} startup {sid!r} command {command!r} must use an absolute path"
                )
            if cmd not in all_paths:
                raise ComposeError(
                    f"package {name!r} startup {sid!r} command {cmd} does not exist "
                    f"in the selected package closure"
                )
            startup_entries.append((sid, action, command, name))
    if set_data["require_init"] and not seen_ttys:
        default_cmd = "/bin/busybox ash"
        if "/bin/busybox" in all_pkg_files:
            startup_entries.append(("tty1", "respawn", default_cmd, "system"))
    header = _inittab_header(Path(inittab_template) if inittab_template else None)
    body_lines = [f"{sid}:{action}:{command}" for sid, action, command, _ in startup_entries]
    inittab_bytes = header + (("\n".join(body_lines) + "\n").encode("utf-8") if body_lines else b"")

    staging_root = staging
    manifest_file_rows: list[tuple[str, str, str]] = []
    manifest_link_rows: list[tuple[str, str]] = []
    for name in ordered_names:
        for entry in sorted(pkg_data[name]["files"], key=lambda e: e["path"]):
            dest = _write_staging_file(
                staging_root, entry["path"], entry["data"], entry["mode"]
            )
            manifest_file_rows.append((entry["path"], str(dest.resolve()), v2.format_mode(entry["mode"])))
    for name in ordered_names:
        for entry in sorted(pkg_data[name]["links"], key=lambda e: e["path"]):
            dest = staging_root / entry["path"].lstrip("/")
            dest.parent.mkdir(parents=True, exist_ok=True)
            if dest.exists() or dest.is_symlink():
                raise ComposeError(f"staging collision writing symlink {entry['path']}")
            os.symlink(entry["target"], dest)
            manifest_link_rows.append((entry["path"], entry["target"]))
    system_link_rows: list[dict[str, str]] = []
    for path, info in sorted(gen_links.items()):
        dest = staging_root / path.lstrip("/")
        dest.parent.mkdir(parents=True, exist_ok=True)
        if dest.exists() or dest.is_symlink():
            raise ComposeError(f"staging collision writing generated link {path}")
        os.symlink(info["target"], dest)
        manifest_link_rows.append((path, info["target"]))
        system_link_rows.append(
            {"path": path, "target": info["target"], "provider": info["provider"]}
        )
    inittab_path = "/etc/inittab"
    inittab_dest = _write_staging_file(staging_root, inittab_path, inittab_bytes, 0o644)
    manifest_file_rows.append((inittab_path, str(inittab_dest.resolve()), "0644"))
    inittab_sha = _sha256(inittab_bytes)

    installed_rows: list[str] = []
    package_file_lists: dict[str, bytes] = {}
    config_baseline_rows: list[tuple[str, str, str, str]] = [
        (inittab_path, "system", inittab_sha, "generated-inittab")
    ]
    for cfg, (owner, sha) in sorted(config_paths.items()):
        config_baseline_rows.append((cfg, owner, sha, "package-config"))
    file_table_rows: list[str] = []
    dir_refs: dict[str, set[str]] = {}

    def add_dir_refs(path: str, owner: str) -> None:
        parent = posixpath.dirname(path)
        while parent and parent != "/":
            dir_refs.setdefault(parent, set()).add(owner)
            parent = posixpath.dirname(parent)

    for epoch, name in enumerate(ordered_names, 1):
        rec = pkg_data[name]["record"]
        pol = package_policies[name]
        disp = "protected" if pol["protected"] else ("explicit" if name in roots else "dependency")
        installed_rows.append(
            "\t".join(
                [
                    name, rec["version"], str(rec["revision"]), rec["domain"],
                    rec["arch"], rec["platform"], rec["abi"], rec["type"],
                    rec["sha256"], str(epoch), disp, rec["deps"], rec["conflicts"],
                    rec["manifest_sha256"],
                ]
            )
        )
        entries_lines = ["# ospkg-files-v2", "# format=2 owner=" + name]
        for entry in sorted(pkg_data[name]["manifest"], key=lambda e: e["path"]):
            path = entry["path"]
            add_dir_refs(path, name)
            if entry["kind"] == "file":
                is_cfg = path in pol["config_files"]
                baseline = entry["sha256"] if is_cfg else "-"
                row_disp = "config" if is_cfg else ("protected" if pol["protected"] else "managed")
                entries_lines.append(
                    "\t".join(
                        ["file", "root", path, name, v2.format_mode(entry["mode"]),
                         entry["sha256"], str(entry["size"]), baseline, row_disp]
                    )
                )
                file_table_rows.append(
                    "\t".join(
                        ["file", path, name, v2.format_mode(entry["mode"]),
                         entry["sha256"], str(entry["size"]), baseline, row_disp]
                    )
                )
            else:
                row_disp = "protected" if pol["protected"] else "managed"
                entries_lines.append(
                    "\t".join(
                        ["symlink", "root", path, name, entry["target"], "-", "0", "-", row_disp]
                    )
                )
                file_table_rows.append(
                    "\t".join(
                        ["symlink", path, name, "-", entry["target"], "0", "-", row_disp]
                    )
                )
        package_file_lists[name] = ("\n".join(entries_lines) + "\n").encode("utf-8")

    system_lines = ["# ospkg-files-v2", "# format=2 owner=system"]
    add_dir_refs(inittab_path, "system")
    system_lines.append(
        "\t".join(
            ["file", "root", inittab_path, "system", "0644", inittab_sha,
             str(len(inittab_bytes)), inittab_sha, "config"]
        )
    )
    file_table_rows.append(
        "\t".join(
            ["file", inittab_path, "system", "0644", inittab_sha,
             str(len(inittab_bytes)), inittab_sha, "config"]
        )
    )
    for link in system_link_rows:
        path = link["path"]
        add_dir_refs(path, "system")
        system_lines.append(
            "\t".join(
                ["symlink", "root", path, "system", link["target"], "-", "0", "-", "managed"]
            )
        )
        file_table_rows.append(
            "\t".join(
                ["symlink", path, "system", "-", link["target"], "0", "-", "managed"]
            )
        )
    system_list_bytes = ("\n".join(system_lines) + "\n").encode("utf-8")

    installed_lines = [
        "# ospkg-db-v2",
        "# format=2 target=" + target["profile"] + " arch=" + target["arch"]
        + " platform=" + target["platform"] + " abi=" + target["abi"]
        + " snapshot=" + release["snapshot"],
    ]
    installed_lines.extend(installed_rows)
    installed_bytes = ("\n".join(installed_lines) + "\n").encode("utf-8")

    reserved_files: list[tuple[str, bytes]] = [
        ("/var/lib/pkg/installed.db", installed_bytes),
        ("/var/lib/pkg/system.list", system_list_bytes),
    ]
    for name in ordered_names:
        reserved_files.append((f"/var/lib/pkg/files/{name}.list", package_file_lists[name]))
    reserved_rows: list[str] = []
    for path, data in reserved_files:
        dest = _write_staging_file(staging_root, path, data, 0o644)
        manifest_file_rows.append((path, str(dest.resolve()), "0644"))
        sha = _sha256(data)
        file_table_rows.append(
            "\t".join(
                ["file", path, "@manager", "0644", sha, str(len(data)), "-", "reserved"]
            )
        )
        reserved_rows.append(f"{path}\tmanager-reserved")
    for path, _ in reserved_files:
        add_dir_refs(path, "system")

    out_files_dir = out / "files"
    out_files_dir.mkdir(parents=True, exist_ok=True)
    (out / "installed.db").write_bytes(installed_bytes)
    (out / "system.list").write_bytes(system_list_bytes)
    for name, data in package_file_lists.items():
        (out_files_dir / f"{name}.list").write_bytes(data)
    meta_dir = out / "meta"
    _write_tsv(
        meta_dir / "commands.tsv",
        "# ospkg-commands-v2 format=2\n",
        [
            f"{action}\t{path}\t{provider}\t{target_provider}"
            for action, path, provider, target_provider in sorted(command_rows, key=lambda r: r[1])
        ],
    )
    _write_tsv(
        meta_dir / "config-baselines.tsv",
        "# ospkg-config-baselines-v2 format=2\n",
        [f"{path}\t{owner}\t{sha}\t{kind}" for path, owner, sha, kind in sorted(config_baseline_rows)],
    )
    directories_rows = []
    for path in sorted(dirs, key=lambda p: (p.count("/"), p)):
        refs = sorted(dir_refs.get(path, set()))
        ref_text = ",".join(refs) if refs else "system"
        directories_rows.append(f"{path}\t0755\t{ref_text}")
    _write_tsv(
        meta_dir / "directories.tsv",
        "# ospkg-directories-v2 format=2\n",
        directories_rows,
    )
    instance_registry.setdefault("/home", set()).add("system")
    _write_tsv(
        meta_dir / "instance-data.tsv",
        "# ospkg-instance-data-v2 format=2\n",
        [
            f"{path}\t{','.join(sorted(owners))}\tkeep"
            for path, owners in sorted(instance_registry.items())
        ],
    )
    _write_tsv(
        meta_dir / "licenses.tsv",
        "# ospkg-licenses-v2 format=2\n",
        [
            f"{name}\t{package_policies[name]['type']}\t{package_policies[name]['license']}\t"
            f"{(','.join(package_policies[name]['license_files']) or '-')}"
            for name in sorted(ordered_names)
        ],
    )
    _write_tsv(
        meta_dir / "reserved.tsv",
        "# ospkg-reserved-v2 format=2\n",
        sorted(reserved_rows),
    )
    _write_tsv(
        meta_dir / "startup.tsv",
        "# ospkg-startup-v2 format=2\n",
        [f"{sid}\t{action}\t{command}\t{owner}" for sid, action, command, owner in startup_entries],
    )

    manifest_lines: list[str] = []
    for path in sorted(dirs, key=lambda p: (p.count("/"), p)):
        manifest_lines.append(f"dir\t{path}")
    for path, src, mode in sorted(manifest_file_rows, key=lambda r: r[0]):
        manifest_lines.append(f"file\t{path}\t{src}\t{mode}")
    for path, target_link in sorted(manifest_link_rows, key=lambda r: r[0]):
        manifest_lines.append(f"symlink\t{path}\t{target_link}")
    manifest_bytes = ("\n".join(manifest_lines) + "\n").encode("utf-8")
    manifest_path.parent.mkdir(parents=True, exist_ok=True)
    manifest_path.write_bytes(manifest_bytes)
    if manifest_path.resolve() != (out / "rootfs.manifest").resolve():
        (out / "rootfs.manifest").write_bytes(manifest_bytes)
    table_rows = list(file_table_rows)
    for path in sorted(dirs, key=lambda p: (p.count("/"), p)):
        table_rows.append(f"dir\t{path}\tsystem\t0755\t-\t0\t-\tdir")
    table_rows.sort(key=lambda line: (line.split("\t")[1], line.split("\t")[0]))
    (out / "file-table.tsv").write_bytes(
        ("kind\tpath\towner\tmode\ttarget_or_sha\tsize\tconfig_baseline\tdisposition\n"
         + "\n".join(table_rows) + "\n").encode("utf-8")
    )

    esp_entries = validate_esp_entries(esp_files or [], esp_dirs or [])
    esp_lines = []
    for entry in esp_entries:
        if entry["kind"] == "dir":
            esp_lines.append(f"dir\t{entry['path']}")
        else:
            esp_lines.append(f"file\t{entry['path']}\t{entry['src']}")
    (out / "esp.manifest").write_bytes(
        ("\n".join(esp_lines) + ("\n" if esp_lines else "")).encode("utf-8")
    )

    return {
        "packages": ordered_names,
        "roots": roots,
        "dirs": sorted(dirs),
        "manifest": str(manifest_path),
        "installed_db": str(out / "installed.db"),
        "file_table": str(out / "file-table.tsv"),
        "esp_manifest": str(out / "esp.manifest"),
        "counts": {
            "packages": len(ordered_names),
            "files": len(manifest_file_rows),
            "links": len(manifest_link_rows),
            "dirs": len(dirs),
        },
    }


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--repo", required=True, type=Path)
    ap.add_argument("--image-set-dir", required=True, type=Path)
    ap.add_argument("--set", dest="image_set", default="compat")
    ap.add_argument("--profile", required=True)
    ap.add_argument("--arch", required=True, choices=["x86_64", "aarch64"])
    ap.add_argument("--platform", required=True)
    ap.add_argument("--abi", required=True)
    ap.add_argument("--staging-dir", required=True, type=Path)
    ap.add_argument("--out-dir", required=True, type=Path)
    ap.add_argument("--manifest", type=Path, default=None)
    ap.add_argument("--inittab-template", type=Path, default=None)
    ap.add_argument("--esp-file", action="append", default=[], metavar="DEST=SRC")
    ap.add_argument("--esp-dir", action="append", default=[], metavar="DIR")
    ap.add_argument("--compressor", type=Path, default=None)
    args = ap.parse_args(argv)
    esp_files: list[tuple[str, Path]] = []
    for item in args.esp_file:
        if "=" not in item:
            print(f"compose: ERROR: --esp-file expects DEST=SRC, got {item!r}", file=sys.stderr)
            return 2
        dest, src = item.split("=", 1)
        esp_files.append((dest, Path(src)))
    try:
        result = compose_repo(
            repo=args.repo,
            image_set_dir=args.image_set_dir,
            image_set=args.image_set,
            target={
                "profile": args.profile,
                "arch": args.arch,
                "platform": args.platform,
                "abi": args.abi,
            },
            staging_dir=args.staging_dir,
            out_dir=args.out_dir,
            manifest_path=args.manifest or (args.out_dir / "rootfs.manifest"),
            inittab_template=args.inittab_template,
            esp_files=esp_files,
            esp_dirs=args.esp_dir,
            compressor=args.compressor,
        )
    except (ComposeError, V2Error, OSError) as exc:
        print(f"compose: ERROR: {exc}", file=sys.stderr)
        return 1
    print(
        f"  [compose] {args.image_set}: {result['counts']['packages']} package(s), "
        f"{result['counts']['files']} file(s), {result['counts']['links']} link(s), "
        f"{result['counts']['dirs']} dir(s) -> {args.manifest or args.out_dir / 'rootfs.manifest'}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
