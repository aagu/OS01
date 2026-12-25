#!/usr/bin/env python3
"""Static lint enforcing the assertion layering policy.

Detects Python tests/audits that read production source files
(``kernel/**``, ``boot/**``, ``user/**``, ``libc/**``, ``runtime/**``,
``include/**``) via ``open()`` / ``read_text()`` / ``read_bytes()`` and
subsequently match or assert on their content via ``re.search`` / ``in``
without a valid exemption in ``config/assertion-exemptions.json``.

Fail-closed:
- Missing or malformed exemption registry -> exit 1
- ``structural-invariant`` exemption missing non-empty ``policy_ref`` -> exit 1
- Any unexempted production source read + text assertion -> exit 1 with ``file:line``
"""

from __future__ import annotations
TEST_MANIFEST = {
    "id": "assertion_policy_audit",
    "layer": "static",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["audit.framework.assertion_policy"],
    "entrypoint": "test-assertion-policy",
}


import argparse
import ast
import json
from pathlib import Path
import sys
from typing import Iterable

REPO_ROOT = Path(__file__).resolve().parents[1]
PROD_DIRS = ("kernel", "boot", "user", "libc", "runtime", "include")
# Build output and test sources are NOT production source: reading them
# cannot be a source-text pin (they are artefacts or test code, not the
# product whose behaviour the assertion is supposed to protect).
NON_PROD_PATHS = (
    ("build",),
    ("hosttests",),
    ("qemutests",),
    ("usr",),
    ("kernel", "selftest"),
    ("user", "systest"),
    ("runtime", "selftest"),
)
PATH_CONSTRUCTORS = ("Path", "PurePath", "PurePosixPath")
DEFAULT_SCAN_DIRS = ("qemutests", "tools")
SELF_FILES = {
    "qemutests/assertion_policy_audit.py",
    "qemutests/test_assertion_policy_audit.py",
}
VALID_REASON_CLASSES = {"structural-invariant", "pending", "console-legacy", "console-scrape-legacy", "tty-interactive"}
REGEX_FUNCS = {"search", "match", "findall", "finditer", "fullmatch"}
ASSERT_FUNCS = {"assertIn", "assertNotIn", "assertRegex", "assertNotRegex"}


def _path_segments(text: str) -> list[str]:
    norm = text.replace("\\", "/")
    return [seg for seg in norm.split("/") if seg not in ("", ".")]


def _is_prod_string(s: str) -> bool:
    """True when the path points into production source.

    The decision is made on whole path SEGMENTS, so the bare "kernel" of
    "root / 'kernel' / 'selftest'" cannot outvote the full path: that path
    is a test source, not production.
    """
    parts = _path_segments(s)
    for excluded in NON_PROD_PATHS:
        width = len(excluded)
        for start in range(len(parts) - width + 1):
            if tuple(parts[start:start + width]) == excluded:
                return False
    # Build wiring is NOT production source: policy §7.1 allows pinning
    # "Makefile 构建规则" and build metadata.  kernel/Makefile lives
    # under a production directory but describes the BUILD, not the
    # product's behaviour.
    if parts and (parts[-1] == "Makefile" or parts[-1].endswith(".mk")):
        return False
    norm = s.replace("\\", "/").lstrip("./")
    for d in PROD_DIRS:
        if norm == d or norm.startswith(d + "/") or ("/" + d + "/") in norm:
            return True
    return False


def _path_literal(node: ast.AST | None, env: dict[str, list[ast.AST]],
                  depth: int = 0) -> tuple[str, bool] | None:
    """Reconstruct the path an expression builds.

    Returns ``(joined_path, complete)``.  ``complete`` is True when the LAST
    path component is a known literal, i.e. when the reconstruction decides
    the question on its own; an unknown root (a CLI argument, a runtime
    directory) contributes an empty segment instead of aborting.
    """
    if node is None or depth > 8:
        return None
    if isinstance(node, ast.Constant) and isinstance(node.value, str):
        return node.value, True
    if isinstance(node, ast.Name):
        for bound in env.get(node.id, []):
            resolved = _path_literal(bound, env, depth + 1)
            if resolved is not None:
                return resolved
        return "", False
    if isinstance(node, ast.BinOp) and isinstance(node.op, ast.Div):
        left = _path_literal(node.left, env, depth + 1)
        right = _path_literal(node.right, env, depth + 1)
        if right is None:
            return None
        left_joined = left[0] if left is not None else ""
        return left_joined + "/" + right[0], right[1]
    if (isinstance(node, ast.Call) and isinstance(node.func, ast.Name)
            and node.func.id in PATH_CONSTRUCTORS and node.args):
        return _path_literal(node.args[0], env, depth + 1)
    return None


def _expr_has_prod_path(
    node: ast.AST,
    env: dict[str, list[ast.AST]],
    visited: set[str] | None = None,
    memo: dict[str, bool] | None = None,
) -> bool:
    if visited is None:
        visited = set()
    if memo is None:
        memo = {}
    # Judge the WHOLE path an expression builds when its last component is
    # known: the bare "kernel" of "root / 'kernel' / 'selftest'" must not
    # outvote the full path (that one is a test source, not production).
    resolved = _path_literal(node, env)
    if resolved is not None and resolved[1]:
        if _is_prod_string(resolved[0]):
            return True
        if not isinstance(node, ast.Name):
            return False
    for sub in ast.walk(node):
        if isinstance(sub, ast.Constant) and isinstance(sub.value, str):
            if _is_prod_string(sub.value):
                return True
        elif isinstance(sub, ast.Name) and sub.id in env:
            if sub.id in memo:
                if memo[sub.id]:
                    return True
                continue
            if sub.id in visited:
                continue
            visited.add(sub.id)
            found = False
            for bound in env[sub.id]:
                if _expr_has_prod_path(bound, env, visited, memo):
                    found = True
                    break
            memo[sub.id] = found
            if found:
                return True
    return False


def _parent_map(tree: ast.AST) -> dict[int, ast.AST]:
    parents: dict[int, ast.AST] = {}
    for node in ast.walk(tree):
        for child in ast.iter_child_nodes(node):
            parents[id(child)] = node
    return parents


def _helper_param_reads(tree: ast.AST) -> dict[int, set[str]]:
    """Map id(function) -> {param names that the function reads through}.

    A read through a parameter carries no path of its own: the concrete path
    arrives at the CALL SITE, which is judged separately.  Counting the
    helper's internal read as well would double-report, and would read the
    parameter name as if it were a directory.
    """
    result: dict[int, set[str]] = {}
    for node in ast.walk(tree):
        if not isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef)):
            continue
        params = {a.arg for a in node.args.args}
        reads: set[str] = set()
        for sub in ast.walk(node):
            if not isinstance(sub, ast.Call):
                continue
            fn = (
                sub.func.id
                if isinstance(sub.func, ast.Name)
                else (sub.func.attr if isinstance(sub.func, ast.Attribute) else "")
            )
            target: ast.AST | None = None
            if fn in ("read_text", "read_bytes") and isinstance(sub.func, ast.Attribute):
                target = sub.func.value
            elif fn == "open" and sub.args and not _is_write_open(sub):
                target = sub.args[0]
            if isinstance(target, ast.Name) and target.id in params:
                reads.add(target.id)
        if reads:
            result[id(node)] = reads
    return result


def _is_param_mediated_read(receiver: ast.AST, node: ast.AST,
                             parents: dict[int, ast.AST],
                             helper_params: dict[int, set[str]]) -> bool:
    """True when the read goes through a path PARAMETER of its function."""
    current = parents.get(id(node))
    while current is not None and not isinstance(
            current, (ast.FunctionDef, ast.AsyncFunctionDef)):
        current = parents.get(id(current))
    if current is None:
        return False
    if not isinstance(receiver, ast.Name):
        return False
    params = helper_params.get(id(current), ())
    return receiver.id in params


def _is_write_open(call: ast.Call) -> bool:
    mode_node: ast.AST | None = None
    if len(call.args) >= 2:
        mode_node = call.args[1]
    else:
        for kw in call.keywords:
            if kw.arg == "mode":
                mode_node = kw.value
                break
    if isinstance(mode_node, ast.Constant) and isinstance(mode_node.value, str):
        return any(ch in mode_node.value for ch in ("w", "a", "x"))
    return False


def _is_binary_open(call: ast.Call) -> bool:
    """True when open() is called in binary mode ("rb")."""
    mode_node: ast.AST | None = None
    if len(call.args) >= 2:
        mode_node = call.args[1]
    else:
        for kw in call.keywords:
            if kw.arg == "mode":
                mode_node = kw.value
                break
    if isinstance(mode_node, ast.Constant) and isinstance(mode_node.value, str):
        return "b" in mode_node.value
    return False


def _collect_env(tree: ast.AST) -> dict[str, list[ast.AST]]:
    env: dict[str, list[ast.AST]] = {}

    def bind(target: ast.AST, value: ast.AST) -> None:
        if isinstance(target, ast.Name):
            env.setdefault(target.id, []).append(value)
        elif isinstance(target, (ast.Tuple, ast.List)):
            for elt in target.elts:
                bind(elt, value)

    for node in ast.walk(tree):
        if isinstance(node, ast.Assign):
            for tgt in node.targets:
                bind(tgt, node.value)
        elif isinstance(node, ast.AnnAssign) and node.value is not None:
            bind(node.target, node.value)
        elif isinstance(node, ast.For):
            bind(node.target, node.iter)
        elif isinstance(node, ast.comprehension):
            bind(node.target, node.iter)
    return env


def _collect_read_helpers(tree: ast.AST) -> dict[str, tuple[int, bool]]:
    """Return {func_name: (param_index, is_text)} for helpers that read a path param.

    ``is_text`` is False for byte reads: a byte comparison against a build
    artefact is an artefact-identity contract, not a source-text pin.
    """
    helpers: dict[str, tuple[int, bool]] = {}
    for node in ast.walk(tree):
        if not isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef)):
            continue
        params = [a.arg for a in node.args.args]
        if not params:
            continue
        for sub in ast.walk(node):
            if not isinstance(sub, ast.Call):
                continue
            fn = (
                sub.func.id
                if isinstance(sub.func, ast.Name)
                else (sub.func.attr if isinstance(sub.func, ast.Attribute) else "")
            )
            target_expr: ast.AST | None = None
            is_text = False
            if fn == "read_text" and isinstance(sub.func, ast.Attribute):
                target_expr = sub.func.value
                is_text = True
            elif fn == "read_bytes" and isinstance(sub.func, ast.Attribute):
                target_expr = sub.func.value
                is_text = False
            elif fn == "open" and sub.args and not _is_write_open(sub):
                target_expr = sub.args[0]
                is_text = not _is_binary_open(sub)
            if isinstance(target_expr, ast.Name) and target_expr.id in params:
                helpers[node.name] = (params.index(target_expr.id), is_text)
                break
            # A path built by division may carry the parameter:
            #     (ROOT / rel).read_text()
            # The concrete path still arrives at the CALL SITE, so the
            # helper must be recognised here or the call site is never
            # judged.
            if isinstance(target_expr, ast.BinOp):
                for part in ast.walk(target_expr):
                    if isinstance(part, ast.Name) and part.id in params:
                        helpers[node.name] = (params.index(part.id), is_text)
                        break
                if node.name in helpers:
                    break
    return helpers


def scan_python_file(path: Path, rel: str) -> list[tuple[int, str]]:
    """Return [(lineno, detail), ...] if file reads production source and asserts on content."""
    try:
        src = path.read_text(encoding="utf-8", errors="replace")
        tree = ast.parse(src, filename=rel)
    except (OSError, SyntaxError):
        return []

    env = _collect_env(tree)
    read_helpers = _collect_read_helpers(tree)
    helper_params = _helper_param_reads(tree)
    parents = _parent_map(tree)
    prod_reads: list[tuple[int, str]] = []
    has_text_assert = False

    for node in ast.walk(tree):
        if isinstance(node, ast.Compare):
            if any(isinstance(op, (ast.In, ast.NotIn)) for op in node.ops):
                has_text_assert = True
        elif isinstance(node, ast.Call):
            fn = (
                node.func.id
                if isinstance(node.func, ast.Name)
                else (node.func.attr if isinstance(node.func, ast.Attribute) else "")
            )
            if fn in REGEX_FUNCS or fn in ASSERT_FUNCS:
                has_text_assert = True

            # A byte read yields bytes, never source text: comparing a
            # staged artefact against the source it came from is an
            # artefact-identity contract, which the policy allows.
            if fn == "read_text" and isinstance(node.func, ast.Attribute):
                # A read through a path parameter is judged at the CALL SITE,
                # which is the only place that knows the concrete path.
                if not _is_param_mediated_read(node.func.value, node, parents, helper_params):
                    if _expr_has_prod_path(node.func.value, env):
                        prod_reads.append((node.lineno, "read_text() on production path"))
            elif fn == "open" and node.args and not _is_write_open(node) and not _is_binary_open(node):
                if _expr_has_prod_path(node.args[0], env):
                    prod_reads.append((node.lineno, "open() on production path"))
            elif isinstance(node.func, ast.Name) and node.func.id in read_helpers:
                idx, is_text = read_helpers[node.func.id]
                if is_text and idx < len(node.args) and _expr_has_prod_path(node.args[idx], env):
                    prod_reads.append(
                        (node.lineno, f"{node.func.id}() on production path")
                    )

    if prod_reads and has_text_assert:
        # Report the first production read line in the file for clear file:line diagnostics.
        prod_reads.sort(key=lambda item: item[0])
        return [prod_reads[0]]
    return []


def load_exemptions(exemptions_path: Path) -> tuple[dict[str, dict], list[str]]:
    errors: list[str] = []
    if not exemptions_path.is_file():
        return {}, [f"{exemptions_path}: missing assertion exemptions file"]
    try:
        data = json.loads(exemptions_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        return {}, [f"{exemptions_path}: failed to parse JSON: {exc}"]

    if not isinstance(data, dict) or not isinstance(data.get("exemptions"), list):
        return {}, [f"{exemptions_path}: expected object with 'exemptions' list"]

    by_path: dict[str, dict] = {}
    for idx, entry in enumerate(data["exemptions"]):
        if not isinstance(entry, dict):
            errors.append(f"{exemptions_path}: exemptions[{idx}] must be an object")
            continue
        rel = entry.get("path")
        reason_class = entry.get("reason_class")
        if not isinstance(rel, str) or not rel.strip():
            errors.append(f"{exemptions_path}: exemptions[{idx}] missing 'path'")
            continue
        if rel in by_path:
            errors.append(f"{exemptions_path}: duplicate exemption path '{rel}'")
            continue
        if reason_class not in VALID_REASON_CLASSES:
            errors.append(
                f"{exemptions_path}: '{rel}' has invalid reason_class {reason_class!r}"
            )
            continue
        if reason_class == "structural-invariant":
            policy_ref = entry.get("policy_ref")
            if not isinstance(policy_ref, str) or not policy_ref.strip():
                errors.append(
                    f"{exemptions_path}: '{rel}' has reason_class='structural-invariant' "
                    "without non-empty 'policy_ref'"
                )
                continue
        by_path[rel] = entry
    return by_path, errors


def iter_python_files(repo_root: Path, scan_dirs: Iterable[str]) -> Iterable[tuple[Path, str]]:
    for rel_dir in scan_dirs:
        base = repo_root / rel_dir
        if not base.is_dir():
            continue
        for path in sorted(base.rglob("*.py")):
            if "__pycache__" in path.parts:
                continue
            rel = path.relative_to(repo_root).as_posix()
            if rel in SELF_FILES:
                continue
            yield path, rel


def find_console_scrape_hits(source_text: str, rel_path: str = "<string>") -> list[tuple[int, str]]:
    """AST rule (no-freeform-console-scrape): flag direct freeform matches on
    variables named serial/console/stdout/output logs when not using testchan."""
    hits: list[tuple[int, str]] = []
    tree = ast.parse(source_text, filename=rel_path)
    log_names = {"serial", "serial_log", "serial_out", "console", "console_out", "output"}
    for node in ast.walk(tree):
        if isinstance(node, ast.Compare):
            if node.comparators and isinstance(node.comparators[0], ast.Name) and node.comparators[0].id in log_names:
                if any(isinstance(op, (ast.In, ast.NotIn)) for op in node.ops):
                    if isinstance(node.left, ast.Constant) and isinstance(node.left.value, str):
                        if "@OS01EV" not in node.left.value and "[TEST]" not in node.left.value:
                            hits.append((node.lineno, f"freeform substring check on '{node.comparators[0].id}'"))
    return hits



def find_legacy_runner_hits(source_text: str, rel_path: str = "<string>") -> list[tuple[int, str]]:
    """Fail-closed AST drift gate (TEST-3 M10) for top-level qemutests/*.py runners.

    Excludes qemutests/harness/* and qemutests/test_*.py unit tests.
    Rejects:
    - ProcessSession imported/used in a QEMU runner (references qemu-system-*)
    - bare subprocess.Popen launching QEMU (references qemu-system-*)
    - RunReport / write_suite_report emitting schema_version=1
    """
    norm = rel_path.replace("\\", "/")
    parts = norm.split("/")
    if len(parts) != 2 or parts[0] != "qemutests" or parts[1].startswith("test_"):
        return []

    try:
        tree = ast.parse(source_text, filename=rel_path)
    except SyntaxError:
        return []

    has_qemu_bin = "qemu-system-" in source_text
    hits: list[tuple[int, str]] = []

    for node in ast.walk(tree):
        if has_qemu_bin and isinstance(node, ast.ImportFrom):
            if any(alias.name == "ProcessSession" for alias in node.names):
                hits.append((
                    node.lineno,
                    "legacy ProcessSession imported in QEMU runner (migrate to MachineSession)",
                ))
        elif isinstance(node, ast.Call):
            fn = (
                node.func.id
                if isinstance(node.func, ast.Name)
                else (node.func.attr if isinstance(node.func, ast.Attribute) else "")
            )
            if has_qemu_bin and fn == "Popen":
                hits.append((
                    node.lineno,
                    "bare subprocess.Popen launching QEMU (migrate to MachineSession)",
                ))
            elif fn in ("RunReport", "write_suite_report"):
                for kw in node.keywords:
                    if kw.arg == "schema_version" and isinstance(kw.value, ast.Constant) and kw.value.value == 1:
                        hits.append((
                            node.lineno,
                            "legacy schema_version=1 RunReport write (emit schema_version=2)",
                        ))
    return hits


def run_audit(
    repo_root: Path,
    exemptions_path: Path,
    scan_dirs: Iterable[str] = DEFAULT_SCAN_DIRS,
) -> tuple[int, list[str]]:
    exemptions, errors = load_exemptions(exemptions_path)
    violations: list[str] = list(errors)

    for path, rel in iter_python_files(repo_root, scan_dirs):
        hits = scan_python_file(path, rel)
        if hits and rel not in exemptions:
            for lineno, detail in hits:
                violations.append(
                    f"{rel}:{lineno}: {detail} with text assertion "
                    "(not exempted in config/assertion-exemptions.json)"
                )

        src = ""
        try:
            src = path.read_text(encoding="utf-8")
            scrape_hits = find_console_scrape_hits(src, rel)
        except (OSError, SyntaxError, UnicodeDecodeError):
            scrape_hits = []
        if scrape_hits:
            entry = exemptions.get(rel)
            if not entry or entry.get("reason_class") != "console-scrape-legacy":
                for lineno, detail in scrape_hits:
                    violations.append(
                        f"{rel}:{lineno}: {detail} "
                        "(no-freeform-console-scrape; migrate to MachineSession/OS01EV v2)"
                    )

        if src:
            for lineno, detail in find_legacy_runner_hits(src, rel):
                violations.append(f"{rel}:{lineno}: {detail}")

    return (1 if violations else 0), violations


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--repo-root", type=Path, default=REPO_ROOT)
    ap.add_argument("--exemptions", type=Path, default=None)
    ap.add_argument("--scan-dirs", nargs="+", default=list(DEFAULT_SCAN_DIRS))
    args = ap.parse_args(argv)

    repo_root = args.repo_root.resolve()
    exemptions_path = (
        args.exemptions.resolve()
        if args.exemptions is not None
        else repo_root / "config" / "assertion-exemptions.json"
    )
    rc, messages = run_audit(repo_root, exemptions_path, args.scan_dirs)
    for msg in messages:
        print(msg, file=sys.stderr)
    if rc == 0:
        print("assertion-policy-audit: PASS")
    return rc


if __name__ == "__main__":
    raise SystemExit(main())
