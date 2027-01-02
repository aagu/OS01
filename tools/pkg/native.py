#!/usr/bin/env python3
"""Native recipe loading and selection helpers for ospkg v2.

Native recipes live in config/packages/<name>/recipe.json and describe files
sourced from OS01 build outputs or version-controlled source tree.  External
packages (built by os01-packages) are described by config/packages/external.json
for runtime packaging metadata (license, type, description, depends).
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.pkg import v2  # noqa: E402
from tools.pkg.v2 import FormatError  # noqa: E402

TOKEN_PREFIXES = ("artifact/", "sysroot/", "source/", "doom-notice/", "doom-assets/")
ARCHES = ("x86_64", "aarch64")


class NativeError(RuntimeError):
    pass


def _validate_rel(value: str, field: str) -> str:
    if not isinstance(value, str) or not value or value.startswith("/") or "\\" in value:
        raise NativeError(f"{field}: invalid relative path {value!r}")
    if any(part in ("", ".", "..") for part in value.split("/")):
        raise NativeError(f"{field}: invalid relative path {value!r}")
    return value


def load_recipe_file(path: Path) -> dict[str, Any]:
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        raise NativeError(f"cannot read recipe {path}: {exc}") from exc
    if not isinstance(data, dict):
        raise NativeError(f"{path}: recipe must be an object")
    name = data.get("name")
    if not isinstance(name, str) or name != path.parent.name:
        raise NativeError(f"{path}: recipe name {name!r} must match directory name")
    try:
        v2.validate_name(name, "recipe name")
        v2.validate_version(data.get("version"), f"{name} version")
        v2.canonical_pkginfo(
            {
                "name": name,
                "version": data.get("version"),
                "revision": data.get("revision"),
                "domain": data.get("domain", "runtime"),
                "arch": "any",
                "platform": "any",
                "abi": "any",
                "type": data.get("type", "user"),
                "deps": data.get("depends", []),
                "conflicts": data.get("conflicts", []),
                "replaces": data.get("replaces", []),
                "description": data.get("description", ""),
                "license": data.get("license"),
                "license_files": data.get("license_files", []),
                "config_files": data.get("config_files", []),
                "instance_dirs": data.get("instance_dirs", []),
                "services": [],
                "startup": [],
                "applets": data.get("applets", []),
                "protected": data.get("protected", False),
                "test_only": data.get("test_only", False),
            },
            "0" * 64,
        )
    except FormatError as exc:
        raise NativeError(f"{path}: {exc}") from exc
    files = data.get("files")
    if not isinstance(files, list) or not files:
        raise NativeError(f"{path}: must declare a non-empty files list")
    seen_paths: set[str] = set()
    for spec in files:
        if not isinstance(spec, dict):
            raise NativeError(f"{path}: file entry must be an object")
        arches = spec.get("arches")
        if arches is not None:
            if not isinstance(arches, list) or any(a not in ARCHES for a in arches):
                raise NativeError(f"{path}: file entry arches must be drawn from {ARCHES}")
        dest = spec.get("path")
        try:
            v2.validate_abs_path(dest, f"{name} file path")
            v2.parse_mode(spec.get("mode"), f"{name} mode for {dest}")
        except FormatError as exc:
            raise NativeError(f"{path}: {exc}") from exc
        if dest in seen_paths:
            raise NativeError(f"{path}: duplicate destination {dest}")
        seen_paths.add(dest)
        src = spec.get("from")
        if not isinstance(src, str) or not any(src.startswith(p) for p in TOKEN_PREFIXES):
            raise NativeError(f"{path}: invalid source token {src!r} for {dest}")
        prefix = next(p for p in TOKEN_PREFIXES if src.startswith(p))
        _validate_rel(src[len(prefix):], f"{name} source {dest}")
    links = data.get("links", [])
    if not isinstance(links, list):
        raise NativeError(f"{path}: links must be a list")
    seen_links: set[str] = set()
    for spec in links:
        if not isinstance(spec, dict):
            raise NativeError(f"{path}: link entry must be an object")
        arches = spec.get("arches")
        if arches is not None:
            if not isinstance(arches, list) or any(a not in ARCHES for a in arches):
                raise NativeError(f"{path}: link entry arches must be drawn from {ARCHES}")
        try:
            v2.validate_abs_path(spec.get("path"), f"{name} link path")
        except FormatError as exc:
            raise NativeError(f"{path}: {exc}") from exc
        if spec.get("path") in seen_links:
            raise NativeError(f"{path}: duplicate link destination {spec.get('path')}")
        seen_links.add(spec.get("path"))
        target = spec.get("target")
        if not isinstance(target, str) or not target or target.startswith("/"):
            raise NativeError(f"{path}: link {spec.get('path')} target must be relative")
    only_arch = data.get("only_arch", [])
    if not isinstance(only_arch, list) or any(a not in ARCHES for a in only_arch):
        raise NativeError(f"{path}: only_arch must be a list drawn from {ARCHES}")
    return data


def load_native_recipes(recipes_dir: Path) -> dict[str, dict[str, Any]]:
    recipes: dict[str, dict[str, Any]] = {}
    if not Path(recipes_dir).is_dir():
        raise NativeError(f"native recipes directory not found: {recipes_dir}")
    for recipe_path in sorted(Path(recipes_dir).glob("*/recipe.json")):
        recipe = load_recipe_file(recipe_path)
        recipes[recipe["name"]] = recipe
    return recipes


def load_external_config(path: Path | None) -> dict[str, dict[str, Any]]:
    if path is None:
        return {}
    path = Path(path)
    if not path.is_file():
        return {}
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        raise NativeError(f"cannot read external config {path}: {exc}") from exc
    if not isinstance(data, dict) or data.get("format") != 1:
        raise NativeError(f"{path}: expected external config format 1")
    packages = data.get("packages")
    if not isinstance(packages, dict):
        raise NativeError(f"{path}: packages must be an object")
    result: dict[str, dict[str, Any]] = {}
    for out_name, entry in packages.items():
        if not isinstance(entry, dict):
            raise NativeError(f"{path}: entry {out_name} must be an object")
        try:
            v2.validate_name(out_name, "external output name")
            v2.validate_name(entry.get("package", out_name), "external package name")
        except FormatError as exc:
            raise NativeError(f"{path}: {exc}") from exc
        result[out_name] = entry
    return result


def _entry_applies(entry: Any, arch: str, field: str) -> Any:
    """Filter list entries that may carry an 'arches' selector."""
    if isinstance(entry, dict) and "arches" in entry:
        arches = entry["arches"]
        if not isinstance(arches, list) or any(a not in ARCHES for a in arches):
            raise NativeError(f"{field}: invalid arches selector {arches!r}")
        if arch not in arches:
            return None
    return entry


def _recipe_string_entries(recipe: dict[str, Any], key: str, arch: str) -> list[str]:
    values = recipe.get(key, [])
    if not isinstance(values, list):
        raise NativeError(f"recipe {recipe['name']}: {key} must be a list")
    out: list[str] = []
    for item in values:
        filtered = _entry_applies(item, arch, f"{recipe['name']}.{key}")
        if filtered is None:
            continue
        if isinstance(filtered, dict):
            if key == "services":
                out.append(f"{filtered['name']}={filtered['exec']}")
            elif key == "startup":
                out.append(f"{filtered['id']}:{filtered['action']}:{filtered['command']}")
            else:
                raise NativeError(f"recipe {recipe['name']}: object entry invalid for {key}")
        elif isinstance(filtered, str):
            out.append(filtered)
        else:
            raise NativeError(f"recipe {recipe['name']}: invalid {key} entry {filtered!r}")
    return out


def recipe_files_for_arch(recipe: dict[str, Any], arch: str) -> list[dict[str, Any]]:
    label = recipe.get("name") or recipe.get("package") or "<unknown>"
    out: list[dict[str, Any]] = []
    for spec in recipe.get("files", []):
        filtered = _entry_applies(spec, arch, f"{label}.files")
        if filtered is not None:
            out.append(filtered)
    return out


def recipe_links_for_arch(recipe: dict[str, Any], arch: str) -> list[dict[str, Any]]:
    label = recipe.get("name") or recipe.get("package") or "<unknown>"
    out: list[dict[str, Any]] = []
    for spec in recipe.get("links", []):
        filtered = _entry_applies(spec, arch, f"{label}.links")
        if filtered is not None:
            out.append(filtered)
    return out


def recipe_pkginfo(
    recipe: dict[str, Any],
    arch: str,
    abi: str,
    platform: str,
) -> dict[str, Any]:
    all_declared_paths = {spec["path"] for spec in recipe.get("files", []) if isinstance(spec, dict) and "path" in spec}
    active_paths = {spec["path"] for spec in recipe_files_for_arch(recipe, arch)}
    config_files = [
        cfg for cfg in recipe.get("config_files", [])
        if cfg in active_paths or cfg not in all_declared_paths
    ]
    return {
        "name": recipe["name"],
        "version": recipe["version"],
        "revision": recipe["revision"],
        "domain": recipe.get("domain", "runtime"),
        "arch": arch,
        "platform": "any",
        "abi": abi,
        "type": recipe.get("type", "user"),
        "reboot_required": recipe.get("reboot_required", False),
        "deps": list(recipe.get("depends", [])),
        "conflicts": list(recipe.get("conflicts", [])),
        "replaces": list(recipe.get("replaces", [])),
        "description": recipe.get("description", ""),
        "license": recipe.get("license"),
        "protected": recipe.get("protected", False),
        "test_only": recipe.get("test_only", False),
        "license_files": list(recipe.get("license_files", [])),
        "config_files": config_files,
        "instance_dirs": list(recipe.get("instance_dirs", [])),
        "services": _recipe_string_entries(recipe, "services", arch),
        "startup": _recipe_string_entries(recipe, "startup", arch),
        "applets": list(recipe.get("applets", [])),
    }


def resolve_source_token(token: str, ctx: dict[str, Path]) -> Path:
    if token.startswith("artifact/"):
        rel = _validate_rel(token[len("artifact/"):], "artifact")
        return ctx["artifact_dir"] / rel
    if token.startswith("sysroot/"):
        rel = _validate_rel(token[len("sysroot/"):], "sysroot")
        return ctx["sysroot"] / rel
    if token.startswith("source/"):
        rel = _validate_rel(token[len("source/"):], "source")
        return ctx["source_root"] / rel
    if token.startswith("doom-notice/"):
        rel = _validate_rel(token[len("doom-notice/"):], "doom-notice")
        return ctx["build_dir"] / "doom-notice" / rel
    if token.startswith("doom-assets/"):
        rel = _validate_rel(token[len("doom-assets/"):], "doom-assets")
        return ctx["build_dir"] / "doom-assets" / rel
    raise NativeError(f"unknown source token {token!r}")


def prereq_token(token: str, ctx: dict[str, Path]) -> list[str]:
    if token.startswith("sysroot/"):
        return ["@stamp:sysroot"]
    if token.startswith("doom-notice/"):
        return ["@stamp:doom-notice"]
    if token.startswith("doom-assets/"):
        return ["@stamp:doom-assets"]
    return [str(resolve_source_token(token, ctx))]


def available_packages(
    recipes: dict[str, dict[str, Any]],
    external_cfg: dict[str, dict[str, Any]],
    arch: str,
) -> dict[str, dict[str, Any]]:
    available: dict[str, dict[str, Any]] = {}
    for name, recipe in recipes.items():
        only_arch = recipe.get("only_arch", [])
        if only_arch and arch not in only_arch:
            continue
        available[name] = {
            "kind": "native",
            "package": name,
            "depends": list(recipe.get("depends", [])),
            "conflicts": list(recipe.get("conflicts", [])),
        "replaces": list(recipe.get("replaces", [])),
            "recipe": recipe,
        }
    for out_name, entry in external_cfg.items():
        only_arch = entry.get("only_arch", [])
        if only_arch and arch not in only_arch:
            continue
        if out_name in available:
            raise NativeError(f"package name {out_name!r} is both native and external")
        available[out_name] = {
            "kind": "external",
            "package": entry.get("package", out_name),
            "depends": list(entry.get("depends", [])),
            "conflicts": list(entry.get("conflicts", [])),
            "replaces": list(entry.get("replaces", [])),
            "entry": entry,
        }
    return available


def select_closure(
    roots: list[str],
    available: dict[str, dict[str, Any]],
) -> list[str]:
    order: list[str] = []
    selected: set[str] = set()
    visiting: set[str] = set()

    def visit(name: str, stack: list[str]) -> None:
        if name in selected:
            return
        if name in visiting:
            raise NativeError("dependency cycle: " + " -> ".join(stack + [name]))
        if name not in available:
            raise NativeError(f"package {name!r} is not declared by any recipe or lock output")
        visiting.add(name)
        for dep in available[name]["depends"]:
            dep_name, _op, _wanted = v2.parse_dep_token(dep)
            visit(dep_name, stack + [name])
        visiting.remove(name)
        selected.add(name)
        order.append(name)

    for root in roots:
        visit(root, [])
    return order


def load_set_roots(set_name: str, set_dir: Path) -> list[str]:
    path = Path(set_dir) / f"{set_name}.json"
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        raise NativeError(f"cannot read image set {path}: {exc}") from exc
    roots = data.get("roots")
    if not isinstance(roots, list) or not roots:
        raise NativeError(f"image set {path} has no roots")
    return list(roots)


def make_context(args: argparse.Namespace) -> dict[str, Path]:
    return {
        "artifact_dir": Path(args.artifact_dir),
        "sysroot": Path(args.sysroot),
        "source_root": Path(args.source_root),
        "build_dir": Path(args.build_dir),
    }


def cmd_prereqs(args: argparse.Namespace) -> int:
    recipes = load_native_recipes(Path(args.recipes_dir))
    external = load_external_config(Path(args.external_config) if args.external_config else None)
    available = available_packages(recipes, external, args.arch)
    if args.package:
        if args.image_set is not None:
            raise NativeError("--package and --set are mutually exclusive")
        if args.package not in available:
            raise NativeError(
                f"package {args.package!r} is not available for arch {args.arch!r}"
            )
        selected = [args.package]
    else:
        image_set = args.image_set if args.image_set is not None else "base"
        roots = load_set_roots(image_set, Path(args.set_dir))
        selected = select_closure(roots, available)
    ctx = make_context(args)
    tokens: list[str] = []
    seen: set[str] = set()
    for name in selected:
        desc = available[name]
        if desc["kind"] == "external":
            token = f"@stamp:{desc['package']}"
            if token not in seen:
                seen.add(token)
                tokens.append(token)
            continue
        for spec in recipe_files_for_arch(desc["recipe"], args.arch):
            for token in prereq_token(spec["from"], ctx):
                if token not in seen:
                    seen.add(token)
                    tokens.append(token)
    print(" ".join(tokens))
    return 0


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    sub = ap.add_subparsers(dest="command")
    p = sub.add_parser("prereqs", help="print make prerequisites for an image set")
    p.add_argument("--recipes-dir", type=Path, default=ROOT / "config" / "packages")
    p.add_argument("--external-config", type=Path, default=ROOT / "config" / "packages" / "external.json")
    p.add_argument("--set-dir", type=Path, default=ROOT / "config" / "image-sets")
    p.add_argument("--set", dest="image_set", default=None)
    p.add_argument("--package", dest="package", default=None)
    p.add_argument("--arch", required=True, choices=ARCHES)
    p.add_argument("--artifact-dir", required=True)
    p.add_argument("--sysroot", required=True)
    p.add_argument("--source-root", required=True)
    p.add_argument("--build-dir", required=True)
    args = ap.parse_args(argv)
    if args.command != "prereqs":
        ap.print_help(sys.stderr)
        return 2
    try:
        return cmd_prereqs(args)
    except (NativeError, FormatError, OSError) as exc:
        print(f"native: ERROR: {exc}", file=sys.stderr)
        print("@prereq-error")
        return 1


if __name__ == "__main__":
    sys.exit(main())
