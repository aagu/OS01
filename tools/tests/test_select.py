#!/usr/bin/env python3
"""Host/static test selection validation shared by the Make entry points."""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path


def _split_words(value: str | None) -> list[str]:
    if not value:
        return []
    return [tok for tok in value.replace(",", " ").split() if tok]


def _require_path(root: Path, token: str) -> Path | None:
    if token.startswith("path:"):
        return root / token[len("path:"):]
    if token.startswith("thirdpart:"):
        return root / "thirdpart" / token[len("thirdpart:"):]
    return None


def select_host_entries(entries: list[dict], scope: str | None, binaries: str | None) -> tuple[list[dict], list[str]]:
    errors: list[str] = []
    host = [e for e in entries if e.get("layer") == "host"]
    bins = _split_words(binaries)
    scopes = _split_words(scope)
    if bins:
        known_bins: dict[str, dict] = {}
        for e in host:
            for b in e.get("binaries", [e["id"]]):
                known_bins[b] = e
        unknown = [b for b in bins if b not in known_bins]
        if unknown:
            errors.append("unknown host test binary/binaries: " + ", ".join(unknown))
        chosen = []
        seen: set[str] = set()
        for b in bins:
            e = known_bins.get(b)
            if e and e["id"] not in seen:
                seen.add(e["id"])
                chosen.append(e)
        return chosen, errors
    if scopes:
        valid_scopes = sorted({e.get("scope", "") for e in host if e.get("scope")})
        unknown_scopes = [s for s in scopes if s not in valid_scopes]
        if unknown_scopes:
            errors.append("unknown SCOPE value(s): " + ", ".join(unknown_scopes) + "; valid: " + ", ".join(valid_scopes))
        chosen = [e for e in host if e.get("scope") in scopes]
        if not chosen and not unknown_scopes:
            errors.append("SCOPE selected no host tests")
        return chosen, errors
    return host, errors


def validate_host_selection(root: Path, scope: str | None, binaries: str | None) -> list[str]:
    catalog_path = root / "config" / "test-catalog.json"
    try:
        data = json.loads(catalog_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        return [f"cannot load {catalog_path}: {exc}"]
    entries = data.get("entries", [])
    chosen, errors = select_host_entries(entries, scope, binaries)
    for entry in chosen:
        tid = entry.get("id", "<unknown>")
        escope = entry.get("scope", "?")
        for token in entry.get("requires", []):
            if token == "sysroot":
                continue
            if token.startswith("package:"):
                pkg_name = token[len("package:"):]
                try:
                    lock_doc = json.loads(
                        (root / "config" / "packages.lock").read_text(encoding="utf-8")
                    )
                    targets = lock_doc.get("targets", {})
                except (OSError, json.JSONDecodeError) as exc:
                    errors.append(
                        f"selected test '{tid}' (scope={escope}) cannot read package lock for '{token}': {exc}"
                    )
                    continue
                missing_pkg = False
                if lock_doc.get("format") == 3:
                    pkg = (lock_doc.get("packages") or {}).get(pkg_name)
                    if not isinstance(pkg, dict) or not isinstance(pkg.get("version"), str):
                        missing_pkg = True
                else:
                    for target_entry in targets.values():
                        pkg = (target_entry.get("packages") or {}).get(pkg_name)
                        if not isinstance(pkg, dict) or pkg.get("source") != "external":
                            missing_pkg = True
                            break
                if missing_pkg or not targets:
                    errors.append(
                        f"selected test '{tid}' (scope={escope}) requires external package '{pkg_name}' "
                        f"in every locked target; dependency chain: {tid} [scope={escope}] -> {token} -> lock missing"
                    )
                continue
            target = _require_path(root, token)
            if target is None:
                errors.append(
                    f"selected test '{tid}' (scope={escope}) has unsupported dependency token '{token}'"
                )
                continue
            missing = not target.exists()
            if not missing and token.startswith("thirdpart:") and target.is_dir():
                missing = not any(target.iterdir())
            if missing:
                rel = target.relative_to(root).as_posix() if target.is_relative_to(root) else str(target)
                errors.append(
                    f"selected test '{tid}' (scope={escope}) requires '{token}' -> '{rel}' is missing; "
                    f"dependency chain: {tid} [scope={escope}] -> {token} -> {rel} (missing)"
                )
    return errors


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", default=".")
    parser.add_argument("--validate", action="store_true")
    parser.add_argument("--scope", default=None)
    parser.add_argument("--binaries", default=None)
    args = parser.parse_args(argv)
    if not args.validate:
        parser.error("--validate is required")
    errors = validate_host_selection(Path(args.root).resolve(), args.scope, args.binaries)
    if errors:
        for err in errors:
            print(f"test-scope: ERROR: {err}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
