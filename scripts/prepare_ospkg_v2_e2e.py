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
import hashlib
import json
import shutil
import subprocess
import sys
from pathlib import Path

SIGNED_SNAPSHOT_A = "e2e-2026-12-19-a"
SIGNED_SNAPSHOT_B = "e2e-2026-12-19-b"
SIGNED_LOCAL_SNAPSHOT = "local-ospkg-v2-e2e"
SIGNED_PACKAGES_LOCK = "e2e-packages.lock"
SIGNED_SOURCE_SET_DIR = "signed-set"
SIGNED_SOURCE_SET = "signed-source"


def _remove_path(path: Path) -> None:
    if path.is_symlink() or path.is_file():
        path.unlink()
    elif path.exists():
        shutil.rmtree(path)


def _expand_version_lock(args: argparse.Namespace, lock: dict) -> dict:
    """Expand a format-3 version lock into a concrete format-2 lock.

    The signed-source flow needs per-target ``packages`` entries with concrete
    digests and revisions.  A format-3 lock pins packages by version only, so
    resolve it against the GCS by-version records (same source the build flow's
    materialize step uses).  Format-2 locks pass through unchanged.
    """
    if lock.get("format") != 3:
        return lock
    if str(args.os01_root) not in sys.path:
        sys.path.insert(0, str(args.os01_root))
    from tools.pkg import _common, version_index  # noqa: E402
    from tools.pkg.cache import Cache  # noqa: E402

    policy = json.loads(
        (Path(args.os01_root) / "config" / "ospkg" / "release-policy.json").read_text(encoding="utf-8")
    )
    store_url = (policy.get("store") or {}).get("url")
    if not isinstance(store_url, str) or not store_url.strip():
        raise RuntimeError("release-policy.json store.url missing; cannot expand format-3 lock")
    try:
        resolved, _ = version_index.resolve_v3_lock_to_v2(
            lock,
            store_url=store_url.strip(),
            cache_root=Cache().root,
            profiles=[args.profile],
        )
    except version_index.VersionIndexError as exc:
        raise RuntimeError(f"cannot expand format-3 lock via by-version records: {exc}") from exc
    return resolved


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

    dirs = {"/etc/ospkg", "/opt/ospkg-v2", repo_in_image}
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



def _write_json(path: Path, data: object) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(data, indent=2, sort_keys=True) + "\n", encoding="utf-8")


def _derive_test_key(key_id: str, channel: str, seed: bytes) -> dict:
    import hashlib as _hashlib

    from tools.pkg import signing

    scalar = _hashlib.sha256(seed).hexdigest()
    return signing.private_key_from_scalar(key_id, channel, scalar)


def _build_signed_source_repo(
    args: argparse.Namespace,
    out: Path,
    lock: dict,
    roots: list[str],
    lock_packages: dict[str, dict],
) -> tuple[dict, Path, Path, str]:
    target_entry = lock["targets"][args.profile]
    e2e_lock = {
        "format": 2,
        "targets": {
            args.profile: {
                **target_entry,
                "packages": {name: lock_packages[name] for name in sorted(lock_packages)},
            }
        },
    }
    e2e_lock_path = out / SIGNED_PACKAGES_LOCK
    _write_json(e2e_lock_path, e2e_lock)

    set_dir = out / SIGNED_SOURCE_SET_DIR
    _remove_path(set_dir)
    set_dir.mkdir(parents=True)
    _write_json(
        set_dir / f"{SIGNED_SOURCE_SET}.json",
        {
            "format": 1,
            "goal": "image",
            "name": SIGNED_SOURCE_SET,
            "roots": list(roots),
        },
    )

    source_repo = out / "signed-source-repo"
    _remove_path(source_repo)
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
        "--set-dir", str(set_dir),
        "--set", SIGNED_SOURCE_SET,
        "--lock", str(e2e_lock_path),
        "--compression", "zstd",
        "--compressor", str(args.compressor),
        "--snapshot", SIGNED_LOCAL_SNAPSHOT,
        "--channel", "local",
        "--output", str(source_repo),
    ]
    subprocess.run(cmd, check=True)
    return e2e_lock, e2e_lock_path, source_repo, target_entry["target"]


def _build_candidate_manifest(
    args: argparse.Namespace,
    out: Path,
    target_entry: dict,
    selected: list[str],
) -> Path:
    external_doc = json.loads(
        (args.os01_root / "config" / "packages" / "external.json").read_text(encoding="utf-8")
    )
    external_packages = external_doc.get("packages", {})
    entries: dict[str, dict] = {}
    for name in selected:
        locked = target_entry["packages"][name]
        if locked.get("source") != "external":
            continue
        ext = external_packages.get(name)
        if not isinstance(ext, dict):
            raise RuntimeError(f"external package {name!r} missing from external.json")
        license_name = ext.get("license")
        if not isinstance(license_name, str) or not license_name:
            raise RuntimeError(f"external package {name!r} has no license in external.json")
        entries[name] = {
            "name": name,
            "version": locked["version"],
            "revision": locked["revision"],
            "recipe_digest": locked["recipe_digest"],
            "source_digest": locked["source_digest"],
            "license": license_name,
        }
    manifest = {
        "format": 1,
        "profile": args.profile,
        "target": target_entry["target"],
        "arch": args.arch,
        "platform": args.platform,
        "abi": args.abi,
        "recipes_commit": target_entry["recipes_commit"],
        "sdk_sha256": target_entry["sdk_sha256"],
        "packages": entries,
    }
    manifest_path = out / "signed-candidate-manifest.json"
    _write_json(manifest_path, manifest)
    return manifest_path


def _setup_signed_source(args: argparse.Namespace, out: Path) -> dict:
    root = args.os01_root
    if str(root) not in sys.path:
        sys.path.insert(0, str(root))
    from tools.pkg import _common, native, release, signing, v2  # noqa: E402

    lock = json.loads(args.lock.read_text(encoding="utf-8"))
    lock = _expand_version_lock(args, lock)
    targets = lock.get("targets")
    if not isinstance(targets, dict) or args.profile not in targets:
        raise RuntimeError(f"lock {args.lock} has no target {args.profile!r}")
    target_entry = targets[args.profile]

    set_path = root / "config" / "image-sets" / f"{args.preinstalled_set}.json"
    set_doc = json.loads(set_path.read_text(encoding="utf-8"))
    image_roots = set_doc.get("roots")
    if not isinstance(image_roots, list) or not image_roots:
        raise RuntimeError(f"image set {set_path} has no roots")

    recipes = native.load_native_recipes(root / "config" / "packages")
    external = native.load_external_config(
        root / "config" / "packages" / "external.json"
    )
    available = native.available_packages(recipes, external, args.arch)
    signed_roots: list[str] = []
    for name in image_roots:
        desc = available.get(name)
        if desc is not None:
            if desc["kind"] == "native" and desc["recipe"].get("test_only"):
                continue
            if desc["kind"] == "external" and desc["entry"].get("test_only"):
                continue
        signed_roots.append(name)
    if not signed_roots:
        raise RuntimeError("no publishable roots remain after excluding test-only packages")
    selected = native.select_closure(signed_roots, available)
    lock_packages = target_entry.get("packages")
    if not isinstance(lock_packages, dict):
        raise RuntimeError(f"lock target {args.profile} has no packages object")
    missing = [name for name in selected if name not in lock_packages]
    if missing:
        raise RuntimeError(f"lock target {args.profile} missing selected packages: {missing}")
    filtered_packages = {name: lock_packages[name] for name in selected}
    excluded = sorted(set(lock_packages) - set(selected))

    e2e_lock, e2e_lock_path, source_repo, target_triple = _build_signed_source_repo(
        args, out, lock, signed_roots, filtered_packages
    )
    manifest_path = _build_candidate_manifest(args, out, target_entry, selected)
    candidate_manifest = json.loads(manifest_path.read_text(encoding="utf-8"))

    trust_path = root / "config" / "ospkg" / "trust-test.json"
    trust = signing.load_trust(trust_path)
    testing_key = _derive_test_key("testing-1", "testing", b"os01-testing-v1")
    stable_key = _derive_test_key("stable-1", "stable", b"os01-stable-v1")
    for key in (testing_key, stable_key):
        match = next((k for k in trust if k["key_id"] == key["key_id"]), None)
        if (
            match is None
            or match.get("channel") != key["channel"]
            or match.get("public_key") != key["public_key"]
        ):
            raise RuntimeError(
                f"derived test key {key['key_id']} does not match {trust_path}"
            )
    policy = json.loads(
        (root / "config" / "ospkg" / "release-policy.json").read_text(encoding="utf-8")
    )

    store = out / "signed-store"
    _remove_path(store)
    evidence = out / "signed-evidence"
    _remove_path(evidence)
    evidence.mkdir(parents=True)

    def current_path(store_root: Path, channel: str) -> Path:
        return (
            store_root
            / "channels"
            / channel
            / args.arch
            / args.platform
            / args.abi
            / "current"
        )

    def save_current(channel: str, name: str) -> Path:
        dest = evidence / name
        shutil.copyfile(current_path(store, channel), dest)
        return dest

    publish_lock = json.loads(json.dumps(e2e_lock))
    for pkg_name, pkg_entry in publish_lock["targets"][args.profile]["packages"].items():
        if pkg_entry.get("source") == "external":
            ext_meta = external.get(pkg_name) if isinstance(external, dict) else None
            if isinstance(ext_meta, dict):
                pkg_rev = _common.validate_packaging_revision(ext_meta, pkg_name, forbid_revision=False)
                if pkg_rev > 0:
                    pkg_entry["revision"] = _common.effective_revision(int(pkg_entry["revision"]), pkg_rev)

    target_repos = {args.profile: str(source_repo)}
    publish_a = release.publish(
        store,
        publish_lock,
        target_repos,
        SIGNED_SNAPSHOT_A,
        1,
        "testing",
        testing_key,
        trust,
        policy,
        candidate_manifests=[candidate_manifest],
        created_at="2026-12-19T00:00:00+00:00",
    )
    testing_snapshot_a = save_current("testing", "testing-snapshot-a.current")

    promote_a = release.promote(
        store,
        SIGNED_SNAPSHOT_A,
        1,
        "stable",
        stable_key,
        trust,
        policy,
    )
    if promote_a["release_sha256"] != publish_a["release_sha256"]:
        raise RuntimeError("promoted stable release_sha256 differs from testing release")
    stable_snapshot_a = save_current("stable", "stable-snapshot-a.current")

    publish_b = release.publish(
        store,
        publish_lock,
        target_repos,
        SIGNED_SNAPSHOT_B,
        2,
        "testing",
        testing_key,
        trust,
        policy,
        candidate_manifests=[candidate_manifest],
        created_at="2026-12-19T00:01:00+00:00",
    )
    testing_initial = save_current("testing", "testing-initial.current")
    stable_initial = save_current("stable", "stable-initial.current")

    testing_info = release.verify_channel(store, args.profile, "testing", trust, policy)
    stable_info = release.verify_channel(store, args.profile, "stable", trust, policy)
    if testing_info["snapshot"] != SIGNED_SNAPSHOT_B or testing_info["current"]["sequence"] != 2:
        raise RuntimeError(f"unexpected initial testing channel: {testing_info['current']}")
    if stable_info["snapshot"] != SIGNED_SNAPSHOT_A or stable_info["current"]["sequence"] != 1:
        raise RuntimeError(f"unexpected initial stable channel: {stable_info['current']}")

    index_path = (
        store
        / "snapshots"
        / SIGNED_SNAPSHOT_B
        / args.arch
        / args.platform
        / args.abi
        / "INDEX.v2"
    )
    _meta, records = v2.parse_index_v2(index_path.read_bytes())
    sqlite = next((rec for rec in records if rec["name"] == "sqlite3"), None)
    if sqlite is None:
        raise RuntimeError("signed source snapshot does not contain sqlite3")

    return {
        "store": str(store.resolve()),
        "evidence_dir": str(evidence.resolve()),
        "lock": str(e2e_lock_path.resolve()),
        "source_repo": str(source_repo.resolve()),
        "profile": args.profile,
        "target": target_triple,
        "arch": args.arch,
        "platform": args.platform,
        "abi": args.abi,
        "snapshot_a": SIGNED_SNAPSHOT_A,
        "snapshot_b": SIGNED_SNAPSHOT_B,
        "release_sha_a": publish_a["release_sha256"],
        "release_sha_b": publish_b["release_sha256"],
        "stable_release_sha": promote_a["release_sha256"],
        "initial": {
            "testing": str(testing_initial.resolve()),
            "stable": str(stable_initial.resolve()),
        },
        "snapshot_a_evidence": {
            "testing": str(testing_snapshot_a.resolve()),
            "stable": str(stable_snapshot_a.resolve()),
        },
        "index_sha_a": stable_info["index_sha256"],
        "index_sha_b": testing_info["index_sha256"],
        "package_names": sorted(selected),
        "excluded_lock_packages": excluded,
        "sqlite3": {
            "version": sqlite["version"],
            "revision": sqlite["revision"],
            "sha256": sqlite["sha256"],
            "size": sqlite["size"],
            "filename": sqlite["filename"],
        },
    }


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
    signed = _setup_signed_source(args, out)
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
        "signed": signed,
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
