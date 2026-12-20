#!/usr/bin/env python3
"""Regenerate the pkg-plan test fixture lock, objects and cache metadata.

The fixture workspace contains copies of the sqlite3 and dte recipes so the
fixture is self-contained (it does not depend on a P checkout).  The committed
objects are tiny opaque payloads; only their digests, sizes and plan semantics
matter for these tests.
"""

from __future__ import annotations

import hashlib
import json
import sys
from pathlib import Path

FIXTURE = Path(__file__).resolve().parent
OS01_ROOT = FIXTURE.parents[3]
sys.path.insert(0, str(OS01_ROOT))

from tools.pkg.plan import compute_output_fingerprint, recipe_digest, source_digest  # noqa: E402


def sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def object_bytes(label: str) -> bytes:
    return f"OS01 pkg-plan fixture object: {label}\n".encode("utf-8")


def make_target(
    *,
    label: str,
    target: str,
    abi: str,
    platform: str,
    arch: str,
    sdk_label: str,
    recipe_digests: dict[str, tuple[str, str]],
) -> dict:
    sdk_sha = sha(f"fixture-sdk:{sdk_label}".encode())
    raw = {
        "libc": {
            "version": "0.1.0",
            "revision": 1,
            "source": "native",
            "recipe_digest": sha(b"native:libc:recipe"),
            "source_digest": sha(b"native:libc:source"),
            "outputs": {"libc": ([], [])},
        },
        "libc-dev": {
            "version": "0.1.0",
            "revision": 1,
            "source": "native",
            "recipe_digest": sha(b"native:libc-dev:recipe"),
            "source_digest": sha(b"native:libc-dev:source"),
            "outputs": {"libc-dev": ([], [])},
        },
        "busybox": {
            "version": "1.36.1",
            "revision": 1,
            "source": "legacy",
            "recipe_digest": sha(b"legacy:busybox:recipe"),
            "source_digest": sha(b"legacy:busybox:source"),
            "outputs": {"busybox": (["libc-dev"], ["libc"])},
        },
        "sqlite3": {
            "version": "3.55.0",
            "revision": 1,
            "source": "external",
            "recipe_digest": recipe_digests["sqlite3"][0],
            "source_digest": recipe_digests["sqlite3"][1],
            "outputs": {
                "sqlite3-dev": (["libc-dev"], []),
                "sqlite3": (["sqlite3-dev", "libc-dev"], []),
            },
        },
        "dte": {
            "version": "1.11.1",
            "revision": 1,
            "source": "external",
            "recipe_digest": recipe_digests["dte"][0],
            "source_digest": recipe_digests["dte"][1],
            "outputs": {"dte": (["libc-dev"], [])},
        },
    }

    # Create payload objects first.
    obj_data: dict[str, bytes] = {}
    obj_digest: dict[str, str] = {}
    for pkg_name, pkg in raw.items():
        for out_name in pkg["outputs"]:
            data = object_bytes(f"{label}:{pkg_name}:{out_name}")
            obj_data[out_name] = data
            obj_digest[out_name] = sha(data)

    # Build node metadata and compute transitive fingerprints bottom-up.
    nodes: dict[str, dict] = {}
    for pkg_name, pkg in raw.items():
        for out_name, (build_edges, runtime_edges) in pkg["outputs"].items():
            nodes[out_name] = {
                "package": pkg_name,
                "name": out_name,
                "version": pkg["version"],
                "revision": pkg["revision"],
                "source": pkg["source"],
                "recipe_digest": pkg["recipe_digest"],
                "source_digest": pkg["source_digest"],
                "sdk_sha256": sdk_sha,
                "target": target,
                "abi": abi,
                "platform": platform,
                "variant": "normal",
                "mode": "release",
                "digest": obj_digest[out_name],
                "size": len(obj_data[out_name]),
                "build_edges": build_edges,
                "runtime_edges": runtime_edges,
            }
    fps: dict[str, str] = {}

    def fp(name: str) -> str:
        if name in fps:
            return fps[name]
        node = nodes[name]
        edges = []
        for edge in node["build_edges"]:
            edges.append(
                {
                    "name": edge,
                    "digest": nodes[edge]["digest"],
                    "fingerprint": fp(edge),
                }
            )
        value = compute_output_fingerprint(node, edges)
        fps[name] = value
        return value

    packages: dict[str, dict] = {}
    for pkg_name, pkg in raw.items():
        outputs: dict[str, dict] = {}
        for out_name, (build_edges, runtime_edges) in pkg["outputs"].items():
            node = nodes[out_name]
            edge_inputs = [
                {
                    "name": edge,
                    "digest": nodes[edge]["digest"],
                    "fingerprint": fp(edge),
                }
                for edge in build_edges
            ]
            outputs[out_name] = {
                "digest": node["digest"],
                "size": node["size"],
                "fingerprint": fp(out_name),
                "build_edges": build_edges,
                "runtime_edges": runtime_edges,
                "build_inputs": edge_inputs,
            }
        packages[pkg_name] = {
            "version": pkg["version"],
            "revision": pkg["revision"],
            "source": pkg["source"],
            "recipe_path": f"packages/{pkg_name}",
            "recipe_digest": pkg["recipe_digest"],
            "source_digest": pkg["source_digest"],
            "outputs": outputs,
        }
    return {
        "snapshot": f"local-pkg-plan-{label}",
        "channel": "local",
        "recipes_commit": "6914c3a39dec94dc25fd6977f0e87d636a915359",
        "sdk_sha256": sdk_sha,
        "target": target,
        "abi": abi,
        "platform": platform,
        "arch": arch,
        "variant": "normal",
        "mode": "release",
        "packages": packages,
    }, obj_data, obj_digest, fps


def main() -> int:
    ws = FIXTURE / "workspace" / "packages"
    recipe_digests = {
        name: (recipe_digest(ws / name), source_digest(ws / name))
        for name in ("sqlite3", "dte")
    }
    x86_target, x86_objs, x86_digests, _ = make_target(
        label="x86_64",
        target="x86_64-unknown-none",
        abi="x86_64-sysv",
        platform="x86_64-uefi",
        arch="x86_64",
        sdk_label="x86_64",
        recipe_digests=recipe_digests,
    )
    arm_target, arm_objs, arm_digests, _ = make_target(
        label="aarch64",
        target="aarch64-none-elf",
        abi="aarch64-aapcs",
        platform="qemu-virt",
        arch="aarch64",
        sdk_label="aarch64",
        recipe_digests=recipe_digests,
    )
    lock = {
        "format": 2,
        "targets": {
            "x86_64-clang": x86_target,
            "aarch64-clang": arm_target,
        },
    }
    lock_text = json.dumps(lock, indent=2, sort_keys=True) + "\n"
    (FIXTURE / "config").mkdir(parents=True, exist_ok=True)
    (FIXTURE / "config" / "packages.lock").write_text(lock_text, encoding="utf-8")
    (FIXTURE / "config" / "image-sets").mkdir(parents=True, exist_ok=True)
    image_set = {
        "format": 1,
        "name": "base",
        "goal": "image",
        "roots": ["busybox", "sqlite3", "dte"],
    }
    (FIXTURE / "config" / "image-sets" / "base.json").write_text(
        json.dumps(image_set, indent=2, sort_keys=True) + "\n", encoding="utf-8"
    )

    obj_store = FIXTURE / "objects" / "sha256"
    obj_store.mkdir(parents=True, exist_ok=True)
    for label, objs, digests in (("x86_64", x86_objs, x86_digests), ("aarch64", arm_objs, arm_digests)):
        for out_name, data in objs.items():
            (obj_store / digests[out_name]).write_bytes(data)

    # Seed the fixture cache with x86_64 normal/release objects only.
    cache_dir = FIXTURE / "cache"
    (cache_dir / ".meta").mkdir(parents=True, exist_ok=True)
    x86_meta_common = {
        "target": "x86_64-unknown-none",
        "abi": "x86_64-sysv",
        "variant": "normal",
        "mode": "release",
        "platform": "x86_64-uefi",
    }
    for out_name, data in x86_objs.items():
        digest = x86_digests[out_name]
        (cache_dir / digest).write_bytes(data)
        meta = {"sha256": digest, **x86_meta_common}
        (cache_dir / ".meta" / f"{digest}.json").write_text(
            json.dumps(meta, sort_keys=True) + "\n", encoding="utf-8"
        )

    # The production root lock starts as an explicit local test lock (task 3).
    root_lock = OS01_ROOT / "config" / "packages.lock"
    root_lock.write_text(lock_text, encoding="utf-8")
    print("fixture packages.lock, image set, objects and cache written")
    return 0


if __name__ == "__main__":
    sys.exit(main())
