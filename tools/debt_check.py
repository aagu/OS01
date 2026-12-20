#!/usr/bin/env python3
"""Deterministic configuration broken-link and retirement record checker."""

from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
import tempfile
from dataclasses import dataclass
from datetime import date
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.pkg import native  # noqa: E402
from tools.pkg.native import ARCHES, NativeError  # noqa: E402

DATE_RE = re.compile(r"^[0-9]{4}-[0-9]{2}-[0-9]{2}$")
RETIREMENTS_REL = "config/retirements.json"
REQUIRED_RETIREMENT_TEXT = ("id", "owner", "reason", "exit_condition", "tracking")


class DebtInputError(RuntimeError):
    """Raised when configuration inputs, git snapshots, or retirements are invalid."""


@dataclass(frozen=True)
class Finding:
    rule: str
    object: str
    reference: str
    scope: str
    location: str

    def identity(self) -> tuple[str, str, str, str]:
        return (self.rule, self.object, self.reference, self.scope)

    def to_dict(self) -> dict[str, str]:
        return {
            "rule": self.rule,
            "object": self.object,
            "reference": self.reference,
            "scope": self.scope,
            "location": self.location,
        }


@dataclass(frozen=True)
class Retirement:
    id: str
    target_path: str
    target_member: tuple[str, ...]
    owner: str
    reason: str
    review_by: date
    exit_condition: str
    tracking: str

    def to_dict(self) -> dict[str, Any]:
        target: dict[str, Any] = {"path": self.target_path}
        if self.target_member:
            target["member"] = list(self.target_member)
        return {
            "id": self.id,
            "target": target,
            "owner": self.owner,
            "reason": self.reason,
            "review_by": self.review_by.isoformat(),
            "exit_condition": self.exit_condition,
            "tracking": self.tracking,
        }


def _normalize_rel_path(value: str, field: str) -> str:
    if not isinstance(value, str) or not value or value.startswith("/") or "\\" in value:
        raise DebtInputError(f"{field}: invalid repo-relative path {value!r}")
    parts = value.split("/")
    if any(part in ("", ".", "..") for part in parts):
        raise DebtInputError(f"{field}: invalid repo-relative path {value!r}")
    return value


def _is_within_root(path: Path, root: Path) -> bool:
    try:
        path.relative_to(root)
        return True
    except ValueError:
        return False


def _validate_tracked_regular_file(
    root: Path,
    tracked: set[str],
    rel: str,
) -> bool:
    """Return True iff rel is a tracked regular file within root (following internal symlinks)."""
    try:
        _normalize_rel_path(rel, "source")
    except DebtInputError:
        return False
    if rel not in tracked:
        return False
    root_real = root.resolve()
    candidate = root / rel
    if not candidate.exists() and not candidate.is_symlink():
        return False
    try:
        resolved = candidate.resolve(strict=True)
    except OSError:
        return False
    if not _is_within_root(resolved, root_real):
        return False
    if not resolved.is_file():
        return False
    try:
        resolved_rel = resolved.relative_to(root_real).as_posix()
    except ValueError:
        return False
    if resolved_rel not in tracked:
        return False
    return True


def _load_recipes_and_external(
    root: Path,
) -> tuple[dict[str, dict[str, Any]], dict[str, dict[str, Any]]]:
    recipes_dir = root / "config" / "packages"
    if not recipes_dir.is_dir():
        return {}, {}
    try:
        recipes = native.load_native_recipes(recipes_dir)
        ext_path = recipes_dir / "external.json"
        external = native.load_external_config(ext_path if ext_path.is_file() else None)
    except NativeError as exc:
        raise DebtInputError(str(exc)) from exc
    return recipes, external


def config_findings(root: Path, tracked: set[str]) -> list[Finding]:
    """Check deterministic config invariants for recipes and image sets."""
    root = Path(root)
    recipes, external = _load_recipes_and_external(root)
    findings: dict[tuple[str, str, str, str], Finding] = {}

    for arch in ARCHES:
        try:
            avail = native.available_packages(recipes, external, arch)
        except NativeError as exc:
            raise DebtInputError(str(exc)) from exc
        for name in sorted(avail):
            desc = avail[name]
            if desc["kind"] != "native":
                continue
            recipe = desc["recipe"]
            location = f"config/packages/{name}/recipe.json"
            try:
                files = native.recipe_files_for_arch(recipe, arch)
            except NativeError as exc:
                raise DebtInputError(str(exc)) from exc
            for spec in files:
                src = spec.get("from", "")
                if not isinstance(src, str) or not src.startswith("source/"):
                    continue
                rel = src[len("source/"):]
                dest = spec.get("path", "")
                if not _validate_tracked_regular_file(root, tracked, rel):
                    f = Finding(
                        rule="recipe-source-missing",
                        object=f"{name}:{dest}",
                        reference=rel,
                        scope=arch,
                        location=location,
                    )
                    findings[f.identity()] = f

    all_declared_packages = set(recipes) | set(external)
    set_dir = root / "config" / "image-sets"
    if set_dir.is_dir():
        for set_path in sorted(set_dir.glob("*.json")):
            set_name = set_path.stem
            rel_set = f"config/image-sets/{set_path.name}"
            if rel_set not in tracked:
                continue
            try:
                roots = native.load_set_roots(set_name, set_dir)
            except NativeError as exc:
                raise DebtInputError(str(exc)) from exc
            for pkg_name in roots:
                if pkg_name not in all_declared_packages:
                    f = Finding(
                        rule="image-root-unknown",
                        object=rel_set,
                        reference=pkg_name,
                        scope="all",
                        location=rel_set,
                    )
                    findings[f.identity()] = f

    return [findings[k] for k in sorted(findings)]


def _parse_iso_date(raw: Any, field: str) -> date:
    if not isinstance(raw, str) or not DATE_RE.match(raw):
        raise DebtInputError(f"{field}: expected strict YYYY-MM-DD date, got {raw!r}")
    try:
        return date.fromisoformat(raw)
    except ValueError as exc:
        raise DebtInputError(f"{field}: invalid calendar date {raw!r}") from exc


def _validate_retirement_target(root: Path, tracked: set[str], target: Any, rec_id: str) -> tuple[str, tuple[str, ...]]:
    if not isinstance(target, dict):
        raise DebtInputError(f"retirement {rec_id!r}: target must be an object")
    raw_path = target.get("path")
    rel_path = _normalize_rel_path(raw_path, f"retirement {rec_id!r} target.path")
    if rel_path not in tracked:
        raise DebtInputError(f"retirement {rec_id!r}: target path not tracked: {rel_path}")
    full_path = root / rel_path
    if not full_path.exists() and not full_path.is_symlink():
        raise DebtInputError(f"retirement {rec_id!r}: target path missing: {rel_path}")
    try:
        resolved = full_path.resolve(strict=True)
    except OSError as exc:
        raise DebtInputError(f"retirement {rec_id!r}: cannot resolve target {rel_path}: {exc}") from exc
    if not _is_within_root(resolved, root.resolve()):
        raise DebtInputError(f"retirement {rec_id!r}: target path escapes repository: {rel_path}")

    member_raw = target.get("member")
    if member_raw is None:
        return rel_path, ()
    if not isinstance(member_raw, list) or not member_raw or any(
        not isinstance(k, str) or not k for k in member_raw
    ):
        raise DebtInputError(f"retirement {rec_id!r}: target.member must be a non-empty list of strings")
    try:
        data = json.loads(resolved.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        raise DebtInputError(f"retirement {rec_id!r}: target {rel_path} is not valid JSON: {exc}") from exc
    cur: Any = data
    for key in member_raw:
        if not isinstance(cur, dict) or key not in cur:
            raise DebtInputError(
                f"retirement {rec_id!r}: JSON member {member_raw!r} missing key {key!r} in {rel_path}"
            )
        cur = cur[key]
    return rel_path, tuple(member_raw)


def read_retirements(root: Path, tracked: set[str]) -> list[Retirement]:
    """Read and validate config/retirements.json."""
    root = Path(root)
    path = root / RETIREMENTS_REL
    if RETIREMENTS_REL not in tracked or not path.is_file():
        raise DebtInputError(f"missing tracked retirement registry: {RETIREMENTS_REL}")
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        raise DebtInputError(f"cannot read {RETIREMENTS_REL}: {exc}") from exc
    if not isinstance(data, dict):
        raise DebtInputError(f"{RETIREMENTS_REL}: root must be an object")
    if data.get("schema_version") != 1:
        raise DebtInputError(
            f"{RETIREMENTS_REL}: unsupported schema_version {data.get('schema_version')!r}"
        )
    records = data.get("retirements")
    if not isinstance(records, list):
        raise DebtInputError(f"{RETIREMENTS_REL}: retirements must be a list")

    seen_ids: set[str] = set()
    out: list[Retirement] = []
    for idx, rec in enumerate(records):
        if not isinstance(rec, dict):
            raise DebtInputError(f"{RETIREMENTS_REL}[{idx}]: entry must be an object")
        vals: dict[str, str] = {}
        for field in REQUIRED_RETIREMENT_TEXT:
            val = rec.get(field)
            if not isinstance(val, str) or not val.strip():
                raise DebtInputError(f"{RETIREMENTS_REL}[{idx}]: {field} must be a non-empty string")
            vals[field] = val.strip()
        rec_id = vals["id"]
        if rec_id in seen_ids:
            raise DebtInputError(f"{RETIREMENTS_REL}: duplicate retirement id {rec_id!r}")
        seen_ids.add(rec_id)
        review_by = _parse_iso_date(rec.get("review_by"), f"retirement {rec_id!r} review_by")
        target_path, target_member = _validate_retirement_target(root, tracked, rec.get("target"), rec_id)
        out.append(
            Retirement(
                id=rec_id,
                target_path=target_path,
                target_member=target_member,
                owner=vals["owner"],
                reason=vals["reason"],
                review_by=review_by,
                exit_condition=vals["exit_condition"],
                tracking=vals["tracking"],
            )
        )
    return sorted(out, key=lambda r: r.id)


def _git_run(root: Path, *args: str, text: bool = True) -> subprocess.CompletedProcess[Any]:
    return subprocess.run(
        ["git", *args],
        cwd=root,
        capture_output=True,
        text=text,
    )


def tracked_working_tree_paths(root: Path) -> set[str]:
    """Return git-tracked paths that currently exist on disk (excluding deleted files)."""
    proc = _git_run(root, "ls-files", "-z", text=False)
    if proc.returncode != 0:
        raise DebtInputError(f"git ls-files failed: {proc.stderr.decode('utf-8', errors='replace').strip()}")
    paths: set[str] = set()
    for raw in proc.stdout.split(b"\0"):
        if not raw:
            continue
        rel = raw.decode("utf-8", errors="surrogateescape")
        full = root / rel
        if full.exists() or full.is_symlink():
            paths.add(rel)
    return paths


def _resolve_commit(root: Path, ref: str) -> str:
    proc = _git_run(root, "rev-parse", "--verify", f"{ref}^{{commit}}")
    if proc.returncode != 0:
        raise DebtInputError(f"invalid git base ref {ref!r}: {proc.stderr.strip()}")
    return proc.stdout.strip()


def _ls_tree(root: Path, commit: str) -> dict[str, tuple[str, str]]:
    """Return mapping path -> (mode, sha) from git ls-tree -rz."""
    proc = _git_run(root, "ls-tree", "-rz", commit, text=False)
    if proc.returncode != 0:
        raise DebtInputError(f"git ls-tree failed for {commit}: {proc.stderr.decode('utf-8', errors='replace').strip()}")
    entries: dict[str, tuple[str, str]] = {}
    for raw in proc.stdout.split(b"\0"):
        if not raw:
            continue
        meta, path_b = raw.split(b"\t", 1)
        parts = meta.decode("ascii").split()
        if len(parts) < 3:
            continue
        mode, _obj_type, sha = parts[0], parts[1], parts[2]
        entries[path_b.decode("utf-8", errors="surrogateescape")] = (mode, sha)
    return entries


def _materialize_tree_paths(
    repo_root: Path,
    tree_entries: dict[str, tuple[str, str]],
    staging: Path,
    rel_paths: set[str],
) -> None:
    """Materialize selected blobs/symlinks from git object db into staging."""
    done: set[str] = set()
    queue = sorted(p for p in rel_paths if p in tree_entries)
    while queue:
        rel = queue.pop(0)
        if rel in done:
            continue
        done.add(rel)
        mode, sha = tree_entries[rel]
        dest = staging / rel
        dest.parent.mkdir(parents=True, exist_ok=True)
        proc = _git_run(repo_root, "cat-file", "-p", sha, text=False)
        if proc.returncode != 0:
            raise DebtInputError(f"git cat-file failed for {rel} ({sha})")
        if mode == "120000":
            target = proc.stdout.decode("utf-8", errors="surrogateescape")
            dest.symlink_to(target)
            # If the symlink stays inside staging, materialize its target too.
            if not target.startswith("/"):
                try:
                    norm = (dest.parent / target).resolve().relative_to(staging.resolve()).as_posix()
                    if norm in tree_entries and norm not in done:
                        queue.append(norm)
                except ValueError:
                    pass
        else:
            dest.write_bytes(proc.stdout)


def _baseline_config_findings(repo_root: Path, base_ref: str) -> list[Finding]:
    commit = _resolve_commit(repo_root, base_ref)
    tree_entries = _ls_tree(repo_root, commit)
    tracked = set(tree_entries)
    config_paths = {
        p
        for p in tracked
        if p.startswith("config/packages/") or p.startswith("config/image-sets/")
    }
    with tempfile.TemporaryDirectory(prefix="os01-debt-base-") as tmp:
        staging = Path(tmp)
        _materialize_tree_paths(repo_root, tree_entries, staging, config_paths)
        # Collect source/ paths referenced by recipes in this snapshot
        recipes, _external = _load_recipes_and_external(staging)
        source_paths: set[str] = set()
        for recipe in recipes.values():
            for spec in recipe.get("files", []):
                src = spec.get("from", "")
                if isinstance(src, str) and src.startswith("source/"):
                    source_paths.add(src[len("source/"):])
        _materialize_tree_paths(repo_root, tree_entries, staging, source_paths)
        return config_findings(staging, tracked)


def _format_finding(f: Finding) -> str:
    return f"{f.rule}\t{f.scope}\t{f.object}\t{f.reference}\t({f.location})"


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--root", type=Path, default=ROOT)
    ap.add_argument("--base", default=None, help="git commit/ref to compare against")
    args = ap.parse_args(argv)
    root = args.root.resolve()

    try:
        tracked = tracked_working_tree_paths(root)
        # Retirement errors in current tree always fail with exit code 2.
        read_retirements(root, tracked)
        current = config_findings(root, tracked)
        if args.base is not None:
            baseline = _baseline_config_findings(root, args.base)
            base_keys = {f.identity() for f in baseline}
            report = [f for f in current if f.identity() not in base_keys]
        else:
            report = current
    except DebtInputError as exc:
        print(f"debt-check: ERROR: {exc}", file=sys.stderr)
        return 2

    if report:
        for f in sorted(report, key=lambda item: item.identity()):
            print(_format_finding(f))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
