#!/usr/bin/env python3
"""Regenerate the ospkg-v2 host/guest shared fixtures.

The generated tree contains:
  valid/     one complete local snapshot (release.json, INDEX.v2, objects)
  corrupt/   one subdirectory per rejection case (identity-mismatch,
             manifest-mismatch, cross-platform, duplicate-path, host-package)
  image-sets/valid.json
  expected/  installed.db, file-table.tsv and per-package files/*.list
             produced by composing valid/ into an empty tree.

Run from the repository root or from any working directory:
  python3 tools/tests/fixtures/ospkg-v2/make_fixture.py
"""

from __future__ import annotations

import gzip
import hashlib
import io
import json
import shutil
import sys
import tarfile
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[4]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.pkg import v2  # noqa: E402
from tools.pkg.compose import compose_repo  # noqa: E402

FIXTURE = Path(__file__).resolve().parent
X86_TARGET = {
    "profile": "x86_64-clang",
    "arch": "x86_64",
    "platform": "x86_64-uefi",
    "abi": "x86_64-sysv",
}

ELF_X86 = (
    b"\x7fELF\x02\x01\x01\x00" + b"\x00" * 8
    + (3).to_bytes(2, "little")
    + (62).to_bytes(2, "little")
    + (1).to_bytes(4, "little")
    + (0).to_bytes(8, "little")
    + (64).to_bytes(8, "little")
    + (0).to_bytes(8, "little")
    + (0).to_bytes(4, "little")
    + (64).to_bytes(2, "little")
    + (56).to_bytes(2, "little")
    + (0).to_bytes(2, "little")
    + (0).to_bytes(2, "little")
    + (0).to_bytes(2, "little")
    + (0).to_bytes(2, "little")
)


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def build_pkg(
    *,
    name: str,
    version: str = "1.0.0",
    revision: int = 1,
    domain: str = "runtime",
    arch: str = "x86_64",
    platform: str = "any",
    abi: str = "x86_64-sysv",
    type_: str = "user",
    files: list[tuple[str, bytes, str]] | None = None,
    links: list[tuple[str, str]] | None = None,
    deps: list[str] | None = None,
    conflicts: list[str] | None = None,
    license_: str = "MIT",
    protected: bool = False,
    config_files: list[str] | None = None,
    instance_dirs: list[str] | None = None,
    services: list[str] | None = None,
    startup: list[str] | None = None,
    applets: list[str] | None = None,
    license_files: list[str] | None = None,
    description: str = "ospkg-v2 fixture package",
    test_only: bool = False,
    reboot_required: bool = False,
) -> tuple[bytes, dict]:
    pkg = {
        "name": name,
        "version": version,
        "revision": revision,
        "domain": domain,
        "arch": arch,
        "platform": platform,
        "abi": abi,
        "type": type_,
        "reboot_required": reboot_required,
        "deps": deps or [],
        "conflicts": conflicts or [],
        "description": description,
        "license": license_,
        "protected": protected,
        "config_files": config_files or [],
        "instance_dirs": instance_dirs or [],
        "services": services or [],
        "startup": startup or [],
        "applets": applets or [],
        "license_files": license_files or [],
        "test_only": test_only,
    }
    return v2.build_package_archive(pkg, files or [], links or [], compression="gzip")


def write_snapshot(
    out_dir: Path,
    packages: list[tuple[bytes, dict]],
    roots: list[str],
    *,
    set_name: str = "case",
    require_init: bool = False,
    mutate_records=None,
) -> None:
    if out_dir.exists():
        shutil.rmtree(out_dir)
    out_dir.mkdir(parents=True)
    obj_dir = out_dir / "objects" / "sha256"
    obj_dir.mkdir(parents=True)
    records = []
    for archive, record in packages:
        (obj_dir / record["sha256"]).write_bytes(archive)
        records.append(dict(record))
    if mutate_records is not None:
        mutate_records(records)
    meta = {
        "format": "2",
        "snapshot": "fixture-local",
        "channel": "local",
        "target": X86_TARGET["profile"],
        "arch": X86_TARGET["arch"],
        "platform": X86_TARGET["platform"],
        "abi": X86_TARGET["abi"],
    }
    index_bytes = v2.write_index_v2(records, meta)
    (out_dir / "INDEX.v2").write_bytes(index_bytes)
    v2.write_release(out_dir, index_bytes=index_bytes, meta=meta)
    sets_dir = out_dir / "image-sets"
    sets_dir.mkdir()
    set_data = {
        "format": 1,
        "goal": "image",
        "name": set_name,
        "roots": roots,
        "require_init": require_init,
    }
    (sets_dir / f"{set_name}.json").write_text(
        json.dumps(set_data, indent=2, sort_keys=True) + "\n", encoding="utf-8"
    )


def build_valid() -> None:
    packages = [
        build_pkg(
            name="init",
            description="fixture init",
            protected=True,
            license_="OS01",
            files=[
                ("/bin/init", ELF_X86, "0755"),
                ("/etc/inittab.d/10-tty1.conf", b"tty1:respawn:/bin/busybox ash\n", "0644"),
            ],
            config_files=["/etc/inittab.d/10-tty1.conf"],
        ),
        build_pkg(
            name="busybox",
            description="fixture busybox",
            license_="GPL-2.0-only",
            files=[("/bin/busybox", ELF_X86, "0755")],
            applets=["echo", "sh"],
        ),
        build_pkg(
            name="libfoo",
            description="fixture shared library",
            license_="BSD-2-Clause",
            type_="lib",
            files=[("/lib/libfoo.so", ELF_X86, "0755")],
        ),
        build_pkg(
            name="sqlite3",
            description="fixture sqlite3 database CLI",
            license_="blessing",
            files=[("/bin/sqlite3", ELF_X86, "0755")],
        ),
        build_pkg(
            name="app",
            description="fixture application",
            license_="MIT",
            deps=["libfoo"],
            files=[
                ("/bin/app", ELF_X86, "0755"),
                ("/etc/app.conf", b"enabled=1\n", "0644"),
                ("/usr/share/licenses/app/LICENSE", b"MIT fixture license\n", "0644"),
            ],
            config_files=["/etc/app.conf"],
            license_files=["/usr/share/licenses/app/LICENSE"],
            services=["app=/bin/app"],
            instance_dirs=["/var/lib/app"],
        ),
    ]
    write_snapshot(
        FIXTURE / "valid",
        packages,
        ["init", "busybox", "app"],
        set_name="valid",
        require_init=True,
    )
    sets_dir = FIXTURE / "image-sets"
    if sets_dir.exists():
        shutil.rmtree(sets_dir)
    sets_dir.mkdir(parents=True)
    shutil.copyfile(
        FIXTURE / "valid" / "image-sets" / "valid.json",
        sets_dir / "valid.json",
    )


def tamper_manifest_archive(archive: bytes, record: dict) -> tuple[bytes, dict]:
    raw = v2.decompress_tar_bytes(archive)
    members: list[tuple[tarfile.TarInfo, bytes]] = []
    with tarfile.open(fileobj=io.BytesIO(raw), mode="r:") as tf:
        for member in tf.getmembers():
            data = tf.extractfile(member).read()
            if member.name == "MANIFEST":
                data = data.replace(b"/bin/app", b"/bin/app-tampered", 1)
            members.append((member, data))
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w", format=tarfile.USTAR_FORMAT) as tf:
        for member, data in members:
            info = tarfile.TarInfo(name=member.name)
            info.size = len(data)
            info.mode = member.mode
            info.uid = 0
            info.gid = 0
            info.mtime = 0
            tf.addfile(info, io.BytesIO(data))
    new_archive = v2.compress_tar_bytes(buf.getvalue(), "gzip")
    new_record = dict(record)
    new_record["sha256"] = sha256(new_archive)
    new_record["size"] = len(new_archive)
    new_record["filename"] = "objects/sha256/" + new_record["sha256"]
    return new_archive, new_record


def build_corrupt() -> None:
    corrupt = FIXTURE / "corrupt"
    if corrupt.exists():
        shutil.rmtree(corrupt)
    corrupt.mkdir()

    # identity-mismatch: INDEX.v2 version differs from PKGINFO/record identity.
    archive, record = build_pkg(
        name="alpha", files=[("/bin/alpha", ELF_X86, "0755")]
    )
    def mutate_identity(records: list[dict]) -> None:
        for rec in records:
            if rec["name"] == "alpha":
                rec["version"] = "9.9.9"
    write_snapshot(
        corrupt / "identity-mismatch", [(archive, record)], ["alpha"],
        mutate_records=mutate_identity,
    )

    # manifest-mismatch: object digest matches INDEX, but MANIFEST was altered
    # and no longer matches PKGINFO/INDEX manifest_sha256.
    archive, record = build_pkg(
        name="beta", files=[("/bin/app", ELF_X86, "0755")]
    )
    tampered_archive, tampered_record = tamper_manifest_archive(archive, record)
    write_snapshot(
        corrupt / "manifest-mismatch", [(tampered_archive, tampered_record)], ["beta"]
    )

    # cross-platform: only an aarch64 package exists for an x86_64 target.
    archive, record = build_pkg(
        name="foreign", arch="aarch64", abi="aarch64-aapcs",
        files=[("/bin/foreign", ELF_X86, "0755")],
    )
    write_snapshot(corrupt / "cross-platform", [(archive, record)], ["foreign"])

    # duplicate-path: two packages own the same destination.
    archive_a, rec_a = build_pkg(name="alpha", files=[("/bin/shared", b"a\n", "0755")])
    archive_b, rec_b = build_pkg(name="beta", files=[("/bin/shared", b"b\n", "0755")])
    write_snapshot(
        corrupt / "duplicate-path", [(archive_a, rec_a), (archive_b, rec_b)],
        ["alpha", "beta"],
    )

    # host-package: a host-domain package cannot enter a runtime image.
    archive, record = build_pkg(
        name="hosttool", domain="host", files=[("/usr/bin/tool", ELF_X86, "0755")]
    )
    write_snapshot(corrupt / "host-package", [(archive, record)], ["hosttool"])


def build_expected() -> None:
    expected = FIXTURE / "expected"
    if expected.exists():
        shutil.rmtree(expected)
    expected.mkdir()
    with tempfile.TemporaryDirectory() as td:
        td_p = Path(td)
        result = compose_repo(
            repo=FIXTURE / "valid",
            image_set_dir=FIXTURE / "image-sets",
            image_set="valid",
            target=X86_TARGET,
            staging_dir=td_p / "staging",
            out_dir=td_p / "out",
            manifest_path=td_p / "out" / "rootfs.manifest",
        )
        for name in ("installed.db", "system.list", "rootfs.manifest", "esp.manifest"):
            shutil.copyfile(td_p / "out" / name, expected / name)
        shutil.copyfile(td_p / "out" / "file-table.tsv", expected / "files.tsv")
        (expected / "files").mkdir()
        for pkg in result["packages"]:
            shutil.copyfile(
                td_p / "out" / "files" / f"{pkg}.list",
                expected / "files" / f"{pkg}.list",
            )
        meta_out = expected / "meta"
        meta_out.mkdir()
        for path in (td_p / "out" / "meta").iterdir():
            shutil.copyfile(path, meta_out / path.name)


def main() -> int:
    build_valid()
    build_corrupt()
    build_expected()
    print("ospkg-v2 fixtures regenerated")
    return 0


if __name__ == "__main__":
    sys.exit(main())
