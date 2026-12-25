#!/usr/bin/env python3
"""@os01-test metadata scanner and fail-closed validator."""

from __future__ import annotations

import argparse
import ast
import difflib
import json
from pathlib import Path
import re
import sys
import tempfile
from typing import Any


VALID_LAYERS = frozenset({
    "host",
    "static",
    "kernel_selftest",
    "systest",
    "qemu_e2e",
    "contract",
    "harness",
})
VALID_TIMINGS = frozenset({"strict", "tolerant"})
# Execution metadata.  ``entrypoint`` is the Make target (plus its
# arguments) that runs the case and ``profile`` the build profile it
# needs — both are usable by any non-host layer.  The remaining fields
# describe HOW a *suite* is dispatched (capability / cpu matrix / image
# policy / ...) and are required exactly when ``kind: suite`` is
# declared.  These replace the legacy suite rows that used to live in
# config/test-bridge.json — the bridge only shrinks.
SUITE_FIELDS = (
    "capability",
    "variant",
    "cpus",
    "memory_mib",
    "timeout_s",
    "image_policy",
    "resource",
    "prepare_target",
    "run_target",
)
OPTIONAL_SUITE_FIELDS = ("flavor", "image_var", "runner_module")
SUITE_INT_FIELDS = frozenset({"memory_mib", "timeout_s"})
# Fields whose empty value is meaningful: the suite declares that NO
# dedicated prepare/run Make target exists for it.
SUITE_MAY_BE_EMPTY_FIELDS = frozenset({"prepare_target", "run_target"})
# The only kind a scanned manifest may declare.  ``suite`` marks a
# dispatch root that owns a Make entrypoint; every other layer is a
# plain case.
VALID_KINDS = frozenset({"suite"})
TOLERANT_ALLOWLIST = frozenset({
    "terminal-present",
    "gui",
    "gui-desktop",
    "sched-ap",
    "aarch64-sched-tolerant",
})
VALID_TIERS = frozenset({"pr", "nightly"})
VALID_ISOLATIONS = frozenset({"none", "fork"})
HOST_ONLY_FIELDS = frozenset({"mock", "link", "framework", "isolation"})
ALLOWED_FIELDS = frozenset({
    "id",
    "layer",
    "subsystem",
    "timing",
    "timing-note",
    "tier",
    "mock",
    "link",
    "framework",
    "isolation",
    "acceptance",
    "sources",
    "prod_sources",
    "cflags",
    "defines",
    "include_dirs",
    "mock_headers",
    "variants",
    "subcases",
    "binaries",
    "suite",
    "scenarios",
    "source",
    "kind",
    "entrypoint",
    "profile",
    "scope",
    "requires",
    "subject",
}) | frozenset(SUITE_FIELDS) | frozenset(OPTIONAL_SUITE_FIELDS)

SCOPE_RE = re.compile(r"^[a-z][a-z0-9_-]*$")
REQUIRE_RE = re.compile(r"^(sysroot|path:[A-Za-z0-9._/-]+|thirdpart:[a-z0-9._-]+|package:[a-z0-9._-]+)$")
HOST_SCOPE_BY_SUBSYSTEM = {
    "framework": "core",
    "test-framework": "core",
    "libc": "core",
    "memory": "core",
    "sched": "core",
    "fs": "core",
    "intr": "core",
    "drivers": "core",
    "boot": "core",
    "monitor": "core",
    "userland": "core",
    "userland-ldso": "core",
    "user": "core",
    "usb": "core",
    "ipc": "core",
    "sync": "core",
    "gui": "gui",
    "display": "gui",
    "wm": "gui",
    "terminal": "gui",
    "net": "net",
    "doom": "doom",
    "ospkg": "ospkg",
}
SCOPE_REQUIRES_BY_SCOPE = {
    "gui": ["path:libgui"],
    "net": ["path:thirdpart/lwip"],
    "doom": ["package:doomgeneric", "sysroot"],
    "ospkg": ["package:mbedtls", "package:zstd", "package:lz4"],
}
STATIC_REQUIRES_BY_ENTRYPOINT = {
    "test-header-object-audit": ["sysroot"],
    "test-gui-build-audit": ["sysroot"],
    "test-archive-audit": ["sysroot"],
    "test-user-canary": ["sysroot"],
    "test-kernel-runtime-link": ["sysroot"],
}

_C_BLOCK_RE = re.compile(r"/\*\s*@os01-test\b(.*?)\*/", re.DOTALL)
_HOST_CASE_RE = re.compile(r"\bHOST_CASE\s*\(\s*([A-Za-z0-9_]+)\s*,\s*([A-Za-z0-9_]+)\s*,")
_KTEST_CASE_RE = re.compile(r"(?m)^\s*KTEST_CASE(?:_EX)?\s*\(\s*([A-Za-z0-9_]+)\s*,\s*([A-Za-z0-9_]+)\s*,")
_KTEST_CASE_NAMED_RE = re.compile(
    r'(?m)^\s*KTEST_CASE_NAMED\s*\(\s*([A-Za-z0-9_]+)\s*,\s*[A-Za-z0-9_]+\s*,\s*"([A-Za-z0-9_.-]+)"\s*,'
)
_SYSTEST_CASE_RE = re.compile(r"(?m)^\s*SYSTEST_CASE(?:_EX)?\s*\(\s*([A-Za-z0-9_]+)\s*,\s*([A-Za-z0-9_.-]+)\s*,")
_SYSTEST_TABLE_ROW_RE = re.compile(
    r'(?m)^\s*\{\s*"([A-Za-z0-9_.-]+)"\s*,\s*"[^"]*"\s*,\s*[A-Za-z0-9_]+\s*,\s*[01]\s*,\s*[01]\s*\}'
)
_SELFTEST_REG_RE = re.compile(
    r'(?m)^\s*selftest_register(?:_late)?\s*\(\s*"([A-Za-z0-9_.-]+)"'
)
_PY_HEADER_RE = re.compile(r"^\s*#\s*@os01-test\s*$")
_OS01_SCENARIO_RE = re.compile(r"@os01-scenario\s*:\s*([^\n*]+)")


def scan_host_subcases(text: str) -> list[str]:
    """Extract registered HOST_CASE(suite, case, ...) identifiers from C source."""
    return [m.group(2) for m in _HOST_CASE_RE.finditer(text)]


class ScanError(Exception):
    """Fail-closed error during test metadata scanning or validation."""


class ManifestError(ScanError, ValueError):
    """Invalid or malformed @os01-test / TEST_MANIFEST metadata."""


def _parse_kv_lines(lines: list[str]) -> dict[str, Any]:
    raw: dict[str, Any] = {}
    for line in lines:
        stripped = line.strip()
        if not stripped:
            continue
        if ":" not in stripped:
            raise ManifestError(f"expected 'key: value' line, got: {stripped!r}")
        key, val = stripped.split(":", 1)
        key = key.strip()
        val = val.strip()
        if not key:
            raise ManifestError(f"empty key in manifest line: {stripped!r}")
        if key in raw:
            raise ManifestError(f"duplicate key {key!r} in manifest")
        raw[key] = val
    return raw


def _parse_c_block(text: str) -> dict[str, Any] | None:
    match = _C_BLOCK_RE.search(text)
    if not match:
        return None
    body_lines = []
    for line in match.group(1).splitlines():
        s = line.strip()
        if s.startswith("*"):
            s = s[1:].strip()
        body_lines.append(s)
    return _parse_kv_lines(body_lines)


def _parse_py_hash_block(text: str) -> dict[str, Any] | None:
    lines = text.splitlines()
    for idx, line in enumerate(lines):
        if _PY_HEADER_RE.match(line):
            body_lines = []
            for sub in lines[idx + 1 :]:
                s = sub.lstrip()
                if not s.startswith("#"):
                    break
                body_lines.append(s[1:].strip())
            return _parse_kv_lines(body_lines)
    return None


def _parse_py_dict_manifest(text: str) -> list[dict[str, Any]] | None:
    if "TEST_MANIFEST" not in text:
        return None
    try:
        tree = ast.parse(text)
    except SyntaxError as exc:
        raise ManifestError(f"syntax error while parsing TEST_MANIFEST: {exc}") from exc
    for node in tree.body:
        value_node = None
        if isinstance(node, ast.Assign):
            for target in node.targets:
                if isinstance(target, ast.Name) and target.id == "TEST_MANIFEST":
                    value_node = node.value
                    break
        elif isinstance(node, ast.AnnAssign):
            if isinstance(node.target, ast.Name) and node.target.id == "TEST_MANIFEST":
                value_node = node.value
        if value_node is not None:
            try:
                parsed = ast.literal_eval(value_node)
            except (ValueError, SyntaxError) as exc:
                raise ManifestError(
                    f"TEST_MANIFEST must be a literal dict or list of dicts: {exc}"
                ) from exc
            if isinstance(parsed, dict):
                return [parsed]
            if isinstance(parsed, list) and all(isinstance(item, dict) for item in parsed):
                return list(parsed)
            raise ManifestError("TEST_MANIFEST must evaluate to a dict or a list of dicts")
    return None


def _normalize_scenarios(val: Any) -> list[str]:
    if val is None:
        return []
    if isinstance(val, list):
        out: list[str] = []
        for item in val:
            if not isinstance(item, str) or not item.strip():
                raise ManifestError(f"scenario entry must be a non-empty string, got: {item!r}")
            out.append(item.strip())
        return out
    if isinstance(val, str):
        s = val.strip()
        if s.startswith("[") and s.endswith("]"):
            s = s[1:-1].strip()
        if not s:
            return []
        return [part.strip().strip("\"'") for part in s.split(",") if part.strip().strip("\"'")]
    raise ManifestError(f"invalid scenarios value: {val!r}")


def _validate_manifest(raw: dict[str, Any]) -> dict[str, Any]:
    unknown = set(raw.keys()) - ALLOWED_FIELDS
    if unknown:
        raise ManifestError(f"unknown manifest field(s): {sorted(unknown)}")

    test_id = raw.get("id")
    if not isinstance(test_id, str) or not test_id.strip():
        raise ManifestError("manifest missing required non-empty 'id'")
    test_id = test_id.strip()

    layer = raw.get("layer")
    if not isinstance(layer, str) or layer not in VALID_LAYERS:
        raise ManifestError(f"invalid layer {layer!r}; expected one of {sorted(VALID_LAYERS)}")

    subsystem = raw.get("subsystem")
    if not isinstance(subsystem, str) or not subsystem.strip():
        raise ManifestError("manifest missing required non-empty 'subsystem'")
    subsystem = subsystem.strip()

    if layer != "host":
        forbidden = [k for k in HOST_ONLY_FIELDS if k in raw]
        if forbidden:
            raise ManifestError(
                f"field(s) {sorted(forbidden)} are only allowed when layer == 'host' (got layer={layer!r})"
            )

    timing = raw.get("timing", "strict")
    if not isinstance(timing, str) or timing not in VALID_TIMINGS:
        raise ManifestError(f"invalid timing {timing!r}; expected one of {sorted(VALID_TIMINGS)}")

    tier = raw.get("tier", "nightly")
    if not isinstance(tier, str) or tier not in VALID_TIERS:
        raise ManifestError(f"invalid tier {tier!r}; expected one of {sorted(VALID_TIERS)}")

    isolation = raw.get("isolation", "none")
    if not isinstance(isolation, str) or isolation not in VALID_ISOLATIONS:
        raise ManifestError(f"invalid isolation {isolation!r}; expected one of {sorted(VALID_ISOLATIONS)}")

    entry: dict[str, Any] = {
        "id": test_id,
        "layer": layer,
        "subsystem": subsystem,
        "timing": timing,
        "tier": tier,
        "isolation": isolation,
        "scenarios": _normalize_scenarios(raw.get("scenarios")),
    }
    # Execution metadata.
    kind = raw.get("kind")
    if kind is not None:
        if not isinstance(kind, str) or kind not in VALID_KINDS:
            raise ManifestError(
                f"invalid kind {kind!r}; expected one of {sorted(VALID_KINDS)}"
            )
        entry["kind"] = kind
    for field in ("profile", "entrypoint"):
        if field in raw and raw[field] is not None:
            value = raw[field]
            if not isinstance(value, str) or not value.strip():
                raise ManifestError(f"{field} must be a non-empty string")
            entry[field] = value.strip()

    # Suite rows — validated as a group so a half-declared suite can
    # never reach the catalog.
    if kind == "suite":
        missing = [f for f in SUITE_FIELDS if f not in raw]
        if "entrypoint" not in entry:
            missing.append("entrypoint")
        if missing:
            raise ManifestError(
                f"suite {test_id!r} is missing required field(s): {missing}"
            )
        for field in SUITE_FIELDS:
            value = raw[field]
            if field in SUITE_INT_FIELDS:
                if not isinstance(value, int) or isinstance(value, bool) or value <= 0:
                    raise ManifestError(
                        f"suite {test_id!r} field {field!r} must be a positive integer"
                    )
                entry[field] = value
            elif not isinstance(value, str):
                raise ManifestError(
                    f"suite {test_id!r} field {field!r} must be a string"
                )
            elif field in SUITE_MAY_BE_EMPTY_FIELDS:
                # prepare_target / run_target name the Make targets that
                # prepare and run the suite; a suite driven entirely by
                # its entrypoint leaves them empty on purpose.
                entry[field] = value.strip()
            elif not value.strip():
                raise ManifestError(
                    f"suite {test_id!r} field {field!r} must be a non-empty string"
                )
            else:
                entry[field] = value.strip()
        for field in OPTIONAL_SUITE_FIELDS:
            if field in raw and raw[field] is not None:
                value = raw[field]
                if not isinstance(value, str):
                    raise ManifestError(
                        f"suite {test_id!r} field {field!r} must be a string"
                    )
                # An empty override is meaningful: the key's PRESENCE tells
                # the generator to emit the variable, the value says what
                # the suite overrides (empty = no override).
                entry[field] = value.strip()
    if "mock" in raw and raw["mock"] is not None:
        if not isinstance(raw["mock"], str) or not raw["mock"].strip():
            raise ManifestError("mock must be a non-empty string")
        entry["mock"] = raw["mock"].strip()
    if "acceptance" in raw and raw["acceptance"] is not None:
        acc = raw["acceptance"]
        if acc not in ("protocol-or-legacy", "expected-failure", "exit-status"):
            raise ManifestError(f"invalid acceptance {acc!r}")
        entry["acceptance"] = acc
    if "binaries" in raw and raw["binaries"] is not None:
        bins = raw["binaries"]
        if isinstance(bins, str):
            bins = _normalize_scenarios(bins)
        if not isinstance(bins, list) or not all(isinstance(b, str) and b.strip() for b in bins):
            raise ManifestError("binaries must be a list of non-empty strings")
        entry["binaries"] = [b.strip() for b in bins]
    if "link" in raw and raw["link"] is not None:
        if not isinstance(raw["link"], str) or not raw["link"].strip():
            raise ManifestError("link must be a non-empty string")
        entry["link"] = raw["link"].strip()
    if "framework" in raw and raw["framework"] is not None:
        if raw["framework"] not in ("none", "default"):
            raise ManifestError("framework must be 'none' or 'default'")
        if raw["framework"] != "default":
            entry["framework"] = raw["framework"]
    if "source" in raw and raw["source"] is not None:
        if not isinstance(raw["source"], str) or not raw["source"].strip():
            raise ManifestError("source must be a non-empty string")
        entry["source"] = raw["source"].strip()
    if "suite" in raw:
        parent = raw["suite"]
        if layer != "qemu_e2e" or parent != "phase-0":
            raise ManifestError("'suite' currently supports phase-0 QEMU serial cases")
        if not re.fullmatch(r"phase-0\.[a-z][a-z0-9-]*", test_id):
            raise ManifestError("serial case ID must be phase-0.<lowercase-kebab-name>")
        entry["suite"] = parent
    if "timing-note" in raw and raw["timing-note"] is not None:
        if not isinstance(raw["timing-note"], str) or not raw["timing-note"].strip():
            raise ManifestError("timing-note must be a non-empty string")
        entry["timing-note"] = raw["timing-note"].strip()
    if "scope" in raw and raw["scope"] is not None:
        scope = raw["scope"]
        if not isinstance(scope, str) or not SCOPE_RE.fullmatch(scope.strip()):
            raise ManifestError(f"invalid scope {scope!r}; expected a lowercase token")
        entry["scope"] = scope.strip()
    if "requires" in raw and raw["requires"] is not None:
        requires = raw["requires"]
        if isinstance(requires, str):
            text = requires.strip()
            if text in ("", "[]"):
                requires = []
            else:
                if text.startswith("[") and text.endswith("]"):
                    text = text[1:-1]
                requires = [part.strip().strip("\"'") for part in text.replace(",", " ").split() if part.strip().strip("\"'")]
        if not isinstance(requires, list) or any(not isinstance(item, str) or not item.strip() for item in requires):
            raise ManifestError("requires must be a list of non-empty dependency tokens")
        normalized: list[str] = []
        for item in requires:
            token = item.strip()
            if not REQUIRE_RE.fullmatch(token):
                raise ManifestError(f"invalid requires token {token!r}")
            if token not in normalized:
                normalized.append(token)
        entry["requires"] = normalized
    if "subject" in raw and raw["subject"] is not None:
        subject = raw["subject"]
        if not isinstance(subject, str) or not subject.strip():
            raise ManifestError("subject must be a non-empty string")
        entry["subject"] = subject.strip()
    return entry


def _validate_entry_timing(entry: dict[str, Any], root_path: Path) -> None:
    tid = entry.get("id", "<unknown>")
    timing = entry.get("timing", "strict")
    if timing is None:
        timing = "strict"
    if not isinstance(timing, str) or timing not in VALID_TIMINGS:
        raise ScanError(f"invalid timing {timing!r} for {tid!r}; expected one of {sorted(VALID_TIMINGS)}")
    if timing == "tolerant" and tid not in TOLERANT_ALLOWLIST:
        note = entry.get("timing-note")
        if not isinstance(note, str) or not note.strip():
            raise ScanError(
                f"entry {tid!r} has timing='tolerant' outside allowlist without 'timing-note'"
            )
        if not (root_path / note.strip()).is_file():
            raise ScanError(
                f"entry {tid!r} has timing-note={note!r} which does not point to an existing file"
            )


def _classify_entry(entry: dict[str, Any]) -> None:
    """Ensure every catalog entry exposes scope, requires (explicit list) and subject."""
    entry.setdefault("subject", entry.get("link") or entry.get("source") or entry["id"])
    if entry.get("layer") == "host":
        scope = entry.get("scope")
        if scope is None:
            subsystem = entry.get("subsystem", "")
            if subsystem == "ospkg" or entry.get("link") == "ospkg":
                scope = "ospkg"
            elif subsystem in HOST_SCOPE_BY_SUBSYSTEM:
                scope = HOST_SCOPE_BY_SUBSYSTEM[subsystem]
            else:
                raise ScanError(f"unclassified host test {entry['id']!r}: unknown subsystem {subsystem!r}")
            entry["scope"] = scope
        if "requires" not in entry:
            entry["requires"] = list(SCOPE_REQUIRES_BY_SCOPE.get(entry["scope"], []))
    else:
        if "scope" not in entry:
            entry["scope"] = entry.get("layer", "general")
        if "requires" not in entry:
            requires = []
            if entry.get("layer") == "static":
                requires = list(STATIC_REQUIRES_BY_ENTRYPOINT.get(entry.get("entrypoint", ""), []))
            entry["requires"] = requires
    scope = entry.get("scope")
    if not isinstance(scope, str) or not SCOPE_RE.fullmatch(scope):
        raise ScanError(f"entry {entry.get('id')!r} has invalid scope {scope!r}")
    requires = entry.get("requires")
    if not isinstance(requires, list):
        raise ScanError(f"entry {entry.get('id')!r} requires must be a list")
    for token in requires:
        if not isinstance(token, str) or not REQUIRE_RE.fullmatch(token):
            raise ScanError(f"entry {entry.get('id')!r} has invalid requires token {token!r}")
    subject = entry.get("subject")
    if not isinstance(subject, str) or not subject.strip():
        raise ScanError(f"entry {entry.get('id')!r} is missing a subject")


def _host_rulefiles(root_path: Path, host_entries: list[dict[str, Any]]) -> dict[str, list[str]]:
    """Map each host test id to the hosttests/mk files that define its rules."""
    mk_dir = root_path / "hosttests" / "mk"
    if not mk_dir.is_dir():
        return {entry["id"]: [] for entry in host_entries}
    texts: dict[str, str] = {}
    for path in sorted(mk_dir.glob("*.mk")):
        texts[path.name] = path.read_text(encoding="utf-8")
    definers: dict[str, set[str]] = {}
    assign_re = re.compile(r"^\s*(?:define\s+)?([A-Za-z_][A-Za-z0-9_-]*)\s*(?::=|\+=|\?=|=)", re.MULTILINE)
    define_re = re.compile(r"^\s*define\s+([A-Za-z_][A-Za-z0-9_-]*)", re.MULTILINE)
    for name, text in texts.items():
        for var in assign_re.findall(text) + define_re.findall(text):
            definers.setdefault(var, set()).add(name)
    result: dict[str, list[str]] = {}
    ref_re = re.compile(r"\$\(([A-Za-z_][A-Za-z0-9_-]*)\)|\$\{([A-Za-z_][A-Za-z0-9_-]*)\}")
    for entry in host_entries:
        tid = entry["id"]
        binaries = entry.get("binaries", [tid])
        tokens = [tid] + list(binaries)
        seeds: set[str] = set()
        for name, text in texts.items():
            if any(token and re.search(r"(?<![A-Za-z0-9_])" + re.escape(token) + r"(?![A-Za-z0-9_])", text) for token in tokens):
                seeds.add(name)
        if entry.get("link"):
            link = entry["link"]
            for var in (f"LINK_GROUP_{link}", f"LINK_CFLAGS_{link}", f"LINK_LDFLAGS_{link}"):
                seeds.update(definers.get(var, set()))
        if entry.get("mock"):
            seeds.update(definers.get(f"MOCK_PROFILE_{entry['mock']}", set()))
        obj_target_re = re.compile(r"^\s*\$\(TEST_BLD\)/([A-Za-z0-9_.-]+\.(?:o|a))\s*:", re.MULTILINE)
        obj_ref_re = re.compile(r"\$\(TEST_BLD\)/([A-Za-z0-9_.-]+\.(?:o|a))")
        obj_definers: dict[str, set[str]] = {}
        for name, text in texts.items():
            for obj in obj_target_re.findall(text):
                obj_definers.setdefault(obj, set()).add(name)
        changed = True
        while changed:
            changed = False
            for name in list(seeds):
                text = texts.get(name, "")
                for a, b in ref_re.findall(text):
                    for extra in definers.get(a or b, set()):
                        if extra not in seeds:
                            seeds.add(extra)
                            changed = True
                for obj in obj_ref_re.findall(text):
                    for extra in obj_definers.get(obj, set()):
                        if extra not in seeds:
                            seeds.add(extra)
                            changed = True
        seeds.discard("registry.mk")
        seeds.discard("runner.mk")
        result[tid] = sorted(seeds)
    return result


def parse_manifests(text: str) -> list[dict[str, Any]]:
    """Parse every @os01-test manifest carried by one source file.

    A file may declare a single manifest (the usual case) or a list of
    them via ``TEST_MANIFEST = [...]`` — the suite table uses the list
    form because one runner dispatches many suites.
    """
    raw_manifests = _parse_py_dict_manifest(text)
    if raw_manifests is None:
        raw_manifests = []
        c_matches = list(_C_BLOCK_RE.finditer(text))
        if c_matches:
            for match in c_matches:
                body = match.group(1)
                lines = [re.sub(r"^\s*\*\s?", "", line) for line in body.splitlines()]
                raw_manifests.append(_parse_kv_lines(lines))
        else:
            py_block = _parse_py_hash_block(text)
            if py_block is not None:
                raw_manifests = [py_block]
    return [_validate_manifest(raw) for raw in raw_manifests]


def parse_manifest(text: str) -> dict[str, Any] | None:
    """Parse the first @os01-test manifest in source text (single-manifest callers)."""
    manifests = parse_manifests(text)
    return manifests[0] if manifests else None


def _load_bridge(root_path: Path, bridge_path: str | None) -> tuple[set[str], set[str]]:
    if bridge_path is not None:
        bp = Path(bridge_path)
        if not bp.is_file():
            raise ScanError(f"bridge file not found: {bp}")
    else:
        bp = root_path / "config" / "test-bridge.json"
        if not bp.is_file():
            return set(), set()

    try:
        data = json.loads(bp.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise ScanError(f"failed to load bridge {bp}: {exc}") from exc

    bridge_sources: set[str] = set()
    for item in data.get("entries", []):
        src = item.get("source")
        if isinstance(src, str) and src:
            bridge_sources.add(src)

    ignored_sources: set[str] = set()
    for item in data.get("ignored", []):
        if isinstance(item, str):
            ignored_sources.add(item)
        elif isinstance(item, dict):
            src = item.get("source")
            if isinstance(src, str) and src:
                ignored_sources.add(src)
            mod = item.get("id") or item.get("module")
            if isinstance(mod, str) and mod.startswith("qemutests."):
                ignored_sources.add(mod.replace(".", "/") + ".py")
    return bridge_sources, ignored_sources



def _extract_inline_scenarios(text: str, macro_start: int) -> list[str]:
    """Extract @os01-scenario: id1, id2 comments immediately preceding a macro."""
    prefix = text[:macro_start]
    lines = prefix.splitlines()
    comment_lines: list[str] = []
    for line in reversed(lines):
        s = line.strip()
        if not s:
            if comment_lines:
                break
            continue
        if s.startswith("//") or s.startswith("/*") or s.startswith("*") or s.endswith("*/"):
            comment_lines.append(s)
        else:
            break
    found: list[str] = []
    for line in reversed(comment_lines):
        m = _OS01_SCENARIO_RE.search(line)
        if not m:
            continue
        raw = m.group(1).strip()
        if raw.endswith("*/"):
            raw = raw[:-2].strip()
        for part in _normalize_scenarios(raw):
            if part not in found:
                found.append(part)
    return found


def _load_scenario_index(
    root_path: Path,
) -> tuple[dict[tuple[str, str], list[str]], dict[tuple[str, str], list[str]]]:
    """Load config/test-scenarios.json (if present) into (layer, selector) and (layer, source) indexes."""
    sc_path = root_path / "config" / "test-scenarios.json"
    if not sc_path.is_file():
        return {}, {}
    try:
        data = json.loads(sc_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise ScanError(f"failed to load scenarios {sc_path}: {exc}") from exc
    if not isinstance(data, dict) or not isinstance(data.get("scenarios"), list):
        return {}, {}

    by_layer_selector: dict[tuple[str, str], list[str]] = {}
    by_layer_source: dict[tuple[str, str], list[str]] = {}

    def _add(mapping: dict[tuple[str, str], list[str]], key: tuple[str, str], sc_id: str) -> None:
        lst = mapping.setdefault(key, [])
        if sc_id not in lst:
            lst.append(sc_id)

    for sc in data["scenarios"]:
        if not isinstance(sc, dict):
            continue
        sc_id = sc.get("id")
        if not isinstance(sc_id, str) or not sc_id.strip():
            continue
        dec = sc.get("overlap_decision")
        if isinstance(dec, dict) and dec.get("action") in ("remove", "merge"):
            continue
        primary = sc.get("primary")
        if not isinstance(primary, dict):
            continue
        owner = sc.get("owner") or primary.get("layer")
        p_layer = primary.get("layer")
        p_src = primary.get("source")
        p_sel = primary.get("selector")
        if isinstance(p_layer, str) and p_layer:
            if isinstance(p_sel, str) and p_sel:
                _add(by_layer_selector, (p_layer, p_sel), sc_id)
            if isinstance(p_src, str) and p_src:
                _add(by_layer_source, (p_layer, p_src), sc_id)

        for supp in sc.get("supporting") or []:
            if not isinstance(supp, dict):
                continue
            s_layer = supp.get("layer")
            s_src = supp.get("source")
            s_sel = supp.get("selector")
            if not isinstance(s_layer, str) or not s_layer:
                continue
            if s_layer != owner:
                risk = supp.get("distinct_risk")
                if not isinstance(risk, str) or not risk.strip():
                    continue
            if isinstance(s_sel, str) and s_sel:
                _add(by_layer_selector, (s_layer, s_sel), sc_id)
            if isinstance(s_src, str) and s_src:
                _add(by_layer_source, (s_layer, s_src), sc_id)

    return by_layer_selector, by_layer_source


def _derive_scenarios(
    entry: dict[str, Any],
    by_layer_selector: dict[tuple[str, str], list[str]],
    by_layer_source: dict[tuple[str, str], list[str]],
) -> list[str]:
    """Derive scenario IDs for an entry with empty scenarios from test-scenarios.json."""
    layer = entry.get("layer")
    tid = entry.get("id")
    source = entry.get("source")
    subsystem = entry.get("subsystem")
    if not isinstance(layer, str) or not isinstance(tid, str):
        return []

    hits = by_layer_selector.get((layer, tid))
    if hits:
        return sorted(hits)

    if layer == "kernel_selftest" and tid.startswith("ktest."):
        parts = tid.split(".", 2)
        if len(parts) == 3:
            hits = by_layer_selector.get((layer, parts[2]))
            if hits:
                return sorted(hits)
    elif layer == "systest" and tid.startswith("systest."):
        short_id = tid[len("systest."):]
        hits = by_layer_selector.get((layer, short_id))
        if hits:
            return sorted(hits)

    if isinstance(subsystem, str) and subsystem:
        hits = by_layer_selector.get((layer, f"subsystem:{subsystem}"))
        if hits:
            return sorted(hits)

    if isinstance(source, str) and source:
        hits = by_layer_source.get((layer, source))
        if hits and len(hits) == 1:
            return sorted(hits)

    return []


def scan_tree(root: str, bridge_path: str | None = None) -> list[dict[str, Any]]:
    """Scan conventional test locations under root and return validated metadata entries."""
    root_path = Path(root).resolve()
    bridge_sources, ignored_sources = _load_bridge(root_path, bridge_path)
    has_scenario_catalog = (root_path / "config" / "test-scenarios.json").is_file()
    by_layer_selector, by_layer_source = _load_scenario_index(root_path)

    entries: list[dict[str, Any]] = []
    seen_ids: dict[str, str] = {}

    def _record(manifest: dict[str, Any], rel_path: str) -> None:
        tid = manifest["id"]
        if tid in seen_ids:
            raise ScanError(f"duplicate test id {tid!r} in {rel_path} (already in {seen_ids[tid]})")
        _validate_entry_timing(manifest, root_path)
        seen_ids[tid] = rel_path
        manifest["source"] = rel_path
        if not manifest.get("scenarios"):
            derived = _derive_scenarios(manifest, by_layer_selector, by_layer_source)
            if derived:
                manifest["scenarios"] = derived
        if has_scenario_catalog and not manifest.get("scenarios"):
            raise ScanError(
                f"{rel_path}: entry {tid!r} has empty scenarios "
                "(all entries must bind to config/test-scenarios.json)"
            )
        entries.append(manifest)

    # 1. hosttests/cases/test_*.c (fail-closed unless covered by bridge)
    host_dir = root_path / "hosttests" / "cases"
    if host_dir.is_dir():
        for path in sorted(host_dir.glob("test_*.c")):
            rel = path.relative_to(root_path).as_posix()
            text = path.read_text(encoding="utf-8")
            try:
                manifests = parse_manifests(text)
            except ManifestError as exc:
                raise ScanError(f"{rel}: {exc}") from exc
            if manifests:
                subcases = scan_host_subcases(text)
                if not subcases:
                    raise ScanError(
                        f"{rel}: host test must register at least one HOST_CASE(...) "
                        "(legacy main() retired in M10)"
                    )
                for manifest in manifests:
                    if "subcases" not in manifest:
                        manifest["subcases"] = subcases
                    _record(manifest, rel)
            elif rel not in bridge_sources:
                raise ScanError(f"unregistered host test without @os01-test or bridge entry: {rel}")

    # 2. qemutests/*.py (discover any with manifest; fail-closed for test_*.py unless in bridge/ignored)
    qemu_dir = root_path / "qemutests"
    if qemu_dir.is_dir():
        for path in sorted(qemu_dir.glob("*.py")):
            rel = path.relative_to(root_path).as_posix()
            text = path.read_text(encoding="utf-8")
            try:
                manifests = parse_manifests(text)
            except ManifestError as exc:
                raise ScanError(f"{rel}: {exc}") from exc
            if manifests:
                for manifest in manifests:
                    _record(manifest, rel)
            elif path.name.startswith("test_"):
                if rel not in bridge_sources and rel not in ignored_sources:
                    raise ScanError(
                        f"unregistered qemutests module without @os01-test, bridge, or ignored entry: {rel}"
                    )

    # 3. kernel/selftest/test_*.c and runtime/selftest/test_*.c (opt-in)
    for rel_dir in ("kernel/selftest", "runtime/selftest"):
        ks_dir = root_path / rel_dir
        if ks_dir.is_dir():
            for path in sorted(ks_dir.glob("test_*.c")):
                rel = path.relative_to(root_path).as_posix()
                try:
                    manifests = parse_manifests(path.read_text(encoding="utf-8"))
                except ManifestError as exc:
                    raise ScanError(f"{rel}: {exc}") from exc
                if manifests:
                    for manifest in manifests:
                        _record(manifest, rel)

    # 4. Recursive KTEST_CASE / KTEST_CASE_EX / KTEST_CASE_NAMED scan in
    #    kernel/selftest/**/*.c and kernel/fs/*.c
    seen_ktest: set[tuple[str, str]] = set()
    ktest_scan_paths: list[Path] = []
    ks_root = root_path / "kernel" / "selftest"
    if ks_root.is_dir():
        ktest_scan_paths.extend(sorted(ks_root.rglob("*.c")))
    kfs_root = root_path / "kernel" / "fs"
    if kfs_root.is_dir():
        ktest_scan_paths.extend(sorted(kfs_root.glob("*.c")))
    for path in ktest_scan_paths:
        rel = path.relative_to(root_path).as_posix()
        text = path.read_text(encoding="utf-8", errors="replace")
        for regex in (_KTEST_CASE_RE, _KTEST_CASE_NAMED_RE):
            for m in regex.finditer(text):
                suite_id, case_id = m.group(1), m.group(2)
                key = (suite_id, case_id)
                if key in seen_ktest:
                    continue
                seen_ktest.add(key)
                _record({
                    "id": f"ktest.{suite_id}.{case_id}",
                    "layer": "kernel_selftest",
                    "subsystem": suite_id,
                    "timing": "strict",
                    "tier": "nightly",
                    "isolation": "none",
                    "scenarios": _extract_inline_scenarios(text, m.start()),
                }, rel)

    # 5. SYSTEST_CASE / SYSTEST_CASE_EX scan in user/systest/*.c (+ legacy tests[] fallback)
    st_root = root_path / "user" / "systest"
    if st_root.is_dir():
        seen_st: set[str] = set()
        for path in sorted(st_root.glob("*.c")):
            rel = path.relative_to(root_path).as_posix()
            text = path.read_text(encoding="utf-8", errors="replace")
            for m in _SYSTEST_CASE_RE.finditer(text):
                suite_id, case_id = m.group(1), m.group(2)
                if case_id in seen_st:
                    continue
                seen_st.add(case_id)
                _record({
                    "id": f"systest.{case_id}",
                    "layer": "systest",
                    "subsystem": suite_id,
                    "timing": "strict",
                    "tier": "nightly",
                    "isolation": "none",
                    "scenarios": _extract_inline_scenarios(text, m.start()),
                }, rel)
        st_main = st_root / "systest.c"
        if st_main.is_file():
            rel = st_main.relative_to(root_path).as_posix()
            text = st_main.read_text(encoding="utf-8", errors="replace")
            legacy_st = _SYSTEST_TABLE_ROW_RE.search(text)
            if legacy_st:
                raise ScanError(
                    f"{rel}: legacy static tests[] row {legacy_st.group(1)!r} is retired; "
                    "register via SYSTEST_CASE / SYSTEST_CASE_EX"
                )

    # 6. Fail-closed guard against retired selftest_register() calls in kernel/selftest/selftest.c
    ks_main = root_path / "kernel" / "selftest" / "selftest.c"
    if ks_main.is_file():
        rel = ks_main.relative_to(root_path).as_posix()
        text = ks_main.read_text(encoding="utf-8", errors="replace")
        legacy_ks = _SELFTEST_REG_RE.search(text)
        if legacy_ks:
            raise ScanError(
                f"{rel}: legacy selftest_register({legacy_ks.group(1)!r}) is retired; "
                "register via KTEST_CASE / KTEST_CASE_EX / KTEST_CASE_NAMED"
            )

    return entries


GENERATED_REL_PATHS = (
    "config/test-catalog.json",
    "mk/generated/test-registry.mk",
    "mk/generated/test-link-rules.mk",
    "mk/generated/test-dispatch.mk",
    "mk/generated/test-harness-modules.mk",
    "mk/generated/test-scope.mk",
    "config/test-ci-schedule.json",
)


def _load_bridge_raw(root_path: Path, bridge_path: str | None) -> dict[str, Any]:
    if bridge_path is None:
        bp = root_path / "config" / "test-bridge.json"
        if not bp.is_file():
            return {"entries": [], "ignored": []}
    else:
        bp = Path(bridge_path)
        if not bp.is_file():
            raise ScanError(f"bridge file not found: {bp}")
    try:
        data = json.loads(bp.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise ScanError(f"failed to load bridge {bp}: {exc}") from exc
    if not isinstance(data, dict) or "entries" not in data:
        raise ScanError(f"invalid bridge schema in {bp}")
    return data


def _write_if_changed(path: Path, content: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    if path.is_file() and path.read_text(encoding="utf-8") == content:
        return
    path.write_text(content, encoding="utf-8")


def emit(root: str, bridge_path: str | None, outdir: str) -> dict[str, Any]:
    """Merge bridge + scanned manifests (fail-closed on id conflict) and emit catalog + Make fragments."""
    root_path = Path(root).resolve()
    bp = str(Path(bridge_path).resolve()) if bridge_path is not None else None
    bridge_data = _load_bridge_raw(root_path, bp)
    scanned_entries = scan_tree(str(root_path), bridge_path=bp)

    bridge_entries = list(bridge_data.get("entries", []))
    bridge_ids: dict[str, str] = {}
    for item in bridge_entries:
        tid = item.get("id")
        if not isinstance(tid, str) or not tid:
            raise ScanError(f"bridge entry missing id: {item!r}")
        if tid in bridge_ids:
            raise ScanError(f"duplicate id {tid!r} inside bridge")
        bridge_ids[tid] = item.get("source", "<bridge>")

    for item in scanned_entries:
        tid = item["id"]
        if tid in bridge_ids:
            raise ScanError(
                f"id conflict between scanned manifest ({item['source']}) and bridge ({bridge_ids[tid]}): {tid!r}"
            )

    merged_entries = sorted(bridge_entries + scanned_entries, key=lambda e: e["id"])
    # A suite parent may live in the legacy bridge OR in a scanned
    # manifest — the phase-0 serial cases point at the scanned suite
    # table, so the id set must span the merged catalog.
    has_scenario_catalog = (root_path / "config" / "test-scenarios.json").is_file()
    suite_ids = {entry["id"] for entry in merged_entries if entry.get("kind") == "suite"}
    for item in merged_entries:
        _validate_entry_timing(item, root_path)
        _classify_entry(item)
        if has_scenario_catalog and not item.get("scenarios"):
            raise ScanError(
                f"{item.get('source', '<catalog>')}: entry {item['id']!r} has empty scenarios "
                "(all entries must bind to config/test-scenarios.json)"
            )
        if "suite" in item and item["suite"] not in suite_ids:
            raise ScanError(f"{item['source']}: unknown parent suite {item['suite']!r}")
        if "suite" in item and not re.fullmatch(
            r"qemutests/serial_case_[a-z][a-z0-9_]*\.py", item["source"]
        ):
            raise ScanError(f"{item['source']}: serial cases belong in qemutests/serial_case_<name>.py")
    catalog = {
        "schema_version": 2,
        "entries": merged_entries,
        "ignored": bridge_data.get("ignored", []),
    }

    out_root = Path(outdir).resolve()

    # 1. config/test-catalog.json
    _write_if_changed(out_root / "config" / "test-catalog.json", json.dumps(catalog, indent=2) + "\n")

    # 2. mk/generated/test-registry.mk
    host_entries = [e for e in merged_entries if e.get("kind") == "host_test" or e.get("layer") == "host"]
    reg_lines = [
        "# Auto-generated by tools/tests/scan_tests.py — DO NOT EDIT.",
        "HOST_TEST_INVENTORY :=",
        "TEST_BINS :=",
        "TEST_EXIT_STATUS_BINS :=",
    ]
    test_bin_lines: list[str] = []
    exit_bin_lines: list[str] = []
    for e in sorted(host_entries, key=lambda x: x["id"]):
        acceptance = e.get("acceptance", "protocol-or-legacy")
        reg_lines.append(f"HOST_TEST_INVENTORY += {e['id']}:{e['subsystem']}:{acceptance}")
        if acceptance == "expected-failure":
            continue
        bins = e["binaries"] if "binaries" in e else [e["id"]]
        if acceptance == "exit-status":
            for b in bins:
                exit_bin_lines.append(f"TEST_EXIT_STATUS_BINS += $(TEST_BLD)/{b}.elf")
        elif acceptance == "protocol-or-legacy":
            for b in bins:
                test_bin_lines.append(f"TEST_BINS += $(TEST_BLD)/{b}.elf")
    reg_lines.extend(test_bin_lines)
    reg_lines.extend(exit_bin_lines)
    _write_if_changed(out_root / "mk" / "generated" / "test-registry.mk", "\n".join(reg_lines) + "\n")

    # 2b. mk/generated/test-link-rules.mk
    lr_lines = [
        "# Auto-generated by tools/tests/scan_tests.py — DO NOT EDIT.",
    ]
    for e in sorted(host_entries, key=lambda x: x["id"]):
        link = e.get("link")
        mock = e.get("mock")
        isolation = e.get("isolation", "none")
        if not link and isolation != "fork":
            continue
        tid = e["id"]
        cflags = (
            f"$(if $(strip $(LINK_CFLAGS_{link})),$(LINK_CFLAGS_{link}),$(HOST_CFLAGS))"
            if link
            else "$(HOST_CFLAGS)"
        )
        fork_flag = " -DTEST_ISOLATION_FORK=1" if isolation == "fork" else ""
        fw_inc = "" if e.get("framework") == "none" else " $(FRAMEWORK_INC)"
        lr_lines.append("")
        lr_lines.append(f"$(TEST_BLD)/{tid}.o: $(TEST_CASES)/{tid}.c")
        lr_lines.append("\t@mkdir -p $(TEST_BLD)")
        lr_lines.append(f"\t$(HOST_CC) {cflags}{fork_flag}{fw_inc} -c $< -o $@")
        deps = [f"$(TEST_BLD)/{tid}.o"]
        if link:
            deps.append(f"$(LINK_GROUP_{link})")
        if mock:
            deps.append(f"$(MOCK_PROFILE_{mock})")
        ldflags = f"$(HOST_LDFLAGS) $(LINK_LDFLAGS_{link}) " if link else "$(HOST_LDFLAGS) "
        lr_lines.append(f"$(TEST_BLD)/{tid}.elf: {' '.join(deps)}")
        lr_lines.append(f"\t$(HOST_CC) {ldflags}-o $@ $^")
    _write_if_changed(out_root / "mk" / "generated" / "test-link-rules.mk", "\n".join(lr_lines) + "\n")

    # 3. mk/generated/test-dispatch.mk
    suites = sorted([e for e in merged_entries if e.get("kind") == "suite"], key=lambda x: x["id"])
    suite_ids_str = " ".join(s["id"] for s in suites)
    disp_lines = [
        "# Auto-generated by tools/tests/scan_tests.py — DO NOT EDIT.",
        f"TEST_QEMU_SUITE_IDS := {suite_ids_str}",
        "",
    ]
    for s in suites:
        if "flavor" in s:
            disp_lines.append(f"TEST_QEMU_FLAVOR_{s['id']} = {s['flavor']}")
    disp_lines.append("")
    for s in suites:
        if "image_var" in s:
            disp_lines.append(f"TEST_QEMU_IMG_{s['id']} = {s['image_var']}")
    disp_lines.append("")
    disp_lines.append("define TEST_SUITE_CATALOG_DATA")
    for s in suites:
        cols = [
            s["id"],
            s["profile"],
            s["capability"],
            s["variant"],
            s["cpus"],
            str(s["memory_mib"]),
            str(s["timeout_s"]),
            s["image_policy"],
            s["resource"],
            s["tier"],
            s["entrypoint"],
            s["prepare_target"],
            s["run_target"],
            s.get("timing", "strict"),
        ]
        disp_lines.append("\t".join(cols))
    disp_lines.append("endef")
    disp_lines.append("export TEST_SUITE_CATALOG_DATA")
    _write_if_changed(out_root / "mk" / "generated" / "test-dispatch.mk", "\n".join(disp_lines) + "\n")

    # 4. mk/generated/test-harness-modules.mk
    def _harness_module_name(entry: dict[str, Any]) -> str:
        src = entry.get("source", "")
        if isinstance(src, str) and src.endswith(".py"):
            return src[:-3].replace("/", ".")
        return entry["id"]

    harness_mods = sorted(
        _harness_module_name(e)
        for e in merged_entries
        if e.get("layer") == "harness"
    )
    hm_lines = [
        "# Auto-generated by tools/tests/scan_tests.py — DO NOT EDIT.",
        "TEST_HARNESS_MODULES := " + " ".join(harness_mods),
    ]
    _write_if_changed(out_root / "mk" / "generated" / "test-harness-modules.mk", "\n".join(hm_lines) + "\n")

    # 4b. mk/generated/test-scope.mk — per-entry scope/requires/subject and
    # host rule-file mapping used by the Make selection layer.
    host_rulefiles = _host_rulefiles(root_path, host_entries)
    scope_lines = [
        "# Auto-generated by tools/tests/scan_tests.py — DO NOT EDIT.",
        "HOST_TEST_ENTRIES :=" + " " + " ".join(sorted(e["id"] for e in host_entries)),
        "HOST_TEST_SCOPES := " + " ".join(sorted({e["scope"] for e in host_entries})),
        "HOST_TEST_ALL_BINARIES :=" + " " + " ".join(sorted({b for e in host_entries for b in e.get("binaries", [e["id"]])})),
        "HOST_TEST_RUNNABLE_BINS :=" + " " + " ".join(sorted({b for e in host_entries if e.get("acceptance", "protocol-or-legacy") != "expected-failure" for b in e.get("binaries", [e["id"]])})),
    ]
    for e in sorted(host_entries, key=lambda x: x["id"]):
        tid = e["id"]
        bins = e.get("binaries", [tid])
        scope_lines.append(f"HOST_TEST_SCOPE_{tid} := {e['scope']}")
        scope_lines.append(f"HOST_TEST_REQUIRES_{tid} := {' '.join(e['requires'])}")
        scope_lines.append(f"HOST_TEST_SUBJECT_{tid} := {e['subject']}")
        scope_lines.append(f"HOST_TEST_BINARIES_{tid} := {' '.join(bins)}")
        for b in bins:
            scope_lines.append(f"HOST_TEST_ENTRY_OF_BIN_{b} := {tid}")
        scope_lines.append(f"HOST_TEST_RULEFILES_{tid} := {' '.join(host_rulefiles.get(tid, []))}")
    static_cases: list[tuple[str, str, list[str]]] = []
    for e in merged_entries:
        if e.get("layer") != "static":
            continue
        entrypoint = e.get("entrypoint", "")
        if entrypoint.startswith("test-"):
            static_cases.append((entrypoint[len("test-"):], entrypoint, list(e.get("requires", []))))
    static_cases.sort()
    scope_lines.append("STATIC_CASE_NAMES :=" + " " + " ".join(name for name, _, _ in static_cases))
    for name, target, requires in static_cases:
        scope_lines.append(f"STATIC_CASE_TARGET_{name} := {target}")
        scope_lines.append(f"STATIC_CASE_REQUIRES_{name} := {' '.join(requires)}")
    _write_if_changed(out_root / "mk" / "generated" / "test-scope.mk", "\n".join(scope_lines) + "\n")

    # 5. config/test-ci-schedule.json
    nightly_items: list[dict[str, Any]] = []
    for s in suites:
        item: dict[str, Any] = {
            "suite": s["id"],
            "tier": s["tier"],
            "timing": s.get("timing", "strict"),
        }
        if "timing-note" in s and s["timing-note"]:
            item["timing-note"] = s["timing-note"]
        nightly_items.append(item)
    schedule = {"nightly": nightly_items}
    _write_if_changed(out_root / "config" / "test-ci-schedule.json", json.dumps(schedule, indent=2) + "\n")

    return catalog


def check_drift(root: str, bridge_path: str | None, committed_dir: str | None = None) -> list[str]:
    """Re-emit into a temp directory and return list of relative paths that differ from committed_dir."""
    root_path = Path(root).resolve()
    committed_root = Path(committed_dir).resolve() if committed_dir is not None else root_path
    drifted: list[str] = []
    with tempfile.TemporaryDirectory() as tmp:
        emit(str(root_path), bridge_path, tmp)
        tmp_root = Path(tmp)
        for rel in GENERATED_REL_PATHS:
            expected = (tmp_root / rel).read_text(encoding="utf-8")
            actual_path = committed_root / rel
            if not actual_path.is_file():
                drifted.append(rel)
                print(f"drift: missing committed file {rel}", file=sys.stderr)
                continue
            actual = actual_path.read_text(encoding="utf-8")
            if actual != expected:
                drifted.append(rel)
                diff = "".join(
                    difflib.unified_diff(
                        actual.splitlines(keepends=True),
                        expected.splitlines(keepends=True),
                        fromfile=f"a/{rel}",
                        tofile=f"b/{rel}",
                    )
                )
                print(diff, file=sys.stderr)
    return drifted


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Scan and validate @os01-test metadata.")
    parser.add_argument("--root", default=".", help="Repository root directory")
    parser.add_argument("--bridge", default=None, help="Optional explicit path to test-bridge.json")
    parser.add_argument("--check", action="store_true", help="Validate metadata and exit")
    parser.add_argument("--emit", default=None, help="Emit catalog and Make fragments into directory")
    parser.add_argument("--check-drift", action="store_true", help="Verify committed generated files have no drift")
    args = parser.parse_args(argv)

    if not (args.check or args.emit or args.check_drift):
        parser.error("must specify --check, --emit, or --check-drift")

    try:
        if args.emit:
            catalog = emit(args.root, args.bridge, args.emit)
            print(f"scan_tests: emitted {len(catalog['entries'])} catalog entries to {args.emit}")
        if args.check_drift:
            drifted = check_drift(args.root, args.bridge, args.root)
            if drifted:
                print(f"scan_tests: DRIFT DETECTED in {drifted}", file=sys.stderr)
                return 1
            print("scan_tests: OK (no catalog/fragment drift)")
        if args.check and not args.emit and not args.check_drift:
            entries = scan_tree(args.root, bridge_path=args.bridge)
            print(f"scan_tests: OK ({len(entries)} manifest(s) validated)")
    except ScanError as exc:
        print(f"scan_tests: ERROR: {exc}", file=sys.stderr)
        return 1

    return 0


if __name__ == "__main__":
    sys.exit(main())
