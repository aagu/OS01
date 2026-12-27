#!/usr/bin/env python3
"""Read-only Make consumer probes and coverage matrix for OS01 debt reporting."""

from __future__ import annotations

import json
import os
import posixpath
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Callable

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.pkg import native  # noqa: E402
from tools.pkg.native import NativeError  # noqa: E402

PROBES_CONFIG_REL = "config/debt-probes.json"
DEFAULT_TIMEOUT = 30

ALLOWED_ENV_KEYS = (
    "PATH",
    "HOME",
    "TMPDIR",
    "PYTHON",
    "PYTHON3",
    "CLANG",
    "UEFI_CLANG",
    "LLVM_AR",
    "LLVM_NM",
    "LLVM_OBJCOPY",
    "LLVM_OBJDUMP",
    "LLVM_READOBJ",
    "LLVM_READELF",
    "TARGET_LD",
    "HOST_CC",
    "CC",
    "LD",
)


@dataclass(frozen=True)
class ProbeResult:
    id: str
    kind: str  # "image" | "kernel"
    args: tuple[str, ...]
    status: str  # "ok" | "not_applicable" | "error"
    inputs: tuple[str, ...]
    detail: str = ""

    def to_dict(self) -> dict[str, Any]:
        return {
            "id": self.id,
            "kind": self.kind,
            "args": list(self.args),
            "status": self.status,
            "inputs": list(self.inputs),
            "detail": self.detail,
        }


def load_probe_config(root: Path) -> dict[str, Any]:
    path = Path(root) / PROBES_CONFIG_REL
    return json.loads(path.read_text(encoding="utf-8"))


def sanitize_env(source_env: dict[str, str] | None = None) -> dict[str, str]:
    src = os.environ if source_env is None else source_env
    clean: dict[str, str] = {"LC_ALL": "C"}
    for key in ALLOWED_ENV_KEYS:
        val = src.get(key)
        if val is not None:
            clean[key] = val
    if "PATH" not in clean:
        clean["PATH"] = os.environ.get("PATH", "/usr/local/bin:/usr/bin:/bin")
    return clean


MAKE_PROBE_TARGETS = {
    "image": "print-debt-image-inputs",
    "kernel": "print-debt-kernel-sources",
    "boot": "print-debt-boot-sources",
    "libc": "print-debt-libc-sources",
    "user": "print-debt-user-sources",
}

MAKE_PROBE_PREFIX = {
    "kernel": "kernel/",
    "libc": "libc/",
    "user": "user/",
}


def _normalize_repo_path(root: Path, raw: str, *, kind: str) -> str:
    value = raw.strip()
    if not value:
        raise ValueError("empty input path")
    if value.startswith("/"):
        root_str = str(root.resolve()).rstrip("/") + "/"
        if value.startswith(root_str):
            rel = value[len(root_str):]
        else:
            # Outside repo root; keep absolute string for diagnostics.
            return value
    else:
        rel = value
    prefix = MAKE_PROBE_PREFIX.get(kind, "")
    if prefix:
        rel = f"{prefix}{rel}"
    norm = posixpath.normpath(rel)
    if norm.startswith("/") or norm == ".." or norm.startswith("../"):
        return norm
    return norm


def _parse_probe_stdout(root: Path, kind: str, stdout: str) -> tuple[str, ...]:
    expected_tag = "inittab" if kind == "image" else "source"
    inputs: set[str] = set()
    for raw_line in stdout.splitlines():
        if not raw_line.strip():
            continue
        parts = raw_line.split("\t")
        if len(parts) != 2 or parts[0] != expected_tag or not parts[1].strip():
            raise ValueError(f"malformed TSV line for {kind}: {raw_line!r}")
        inputs.add(_normalize_repo_path(root, parts[1], kind=kind))
    if not inputs:
        raise ValueError(f"empty probe output for {kind}")
    return tuple(sorted(inputs))


def run_make_probe(
    root: Path,
    *,
    probe_id: str,
    kind: str,
    profile: str,
    args: list[str],
    timeout: int = DEFAULT_TIMEOUT,
    env: dict[str, str] | None = None,
    runner: Callable[..., subprocess.CompletedProcess[str]] | None = None,
) -> ProbeResult:
    """Execute one read-only Make query probe and return a structured ProbeResult."""
    root = Path(root).resolve()
    target = MAKE_PROBE_TARGETS.get(kind)
    if target is None:
        return ProbeResult(
            id=probe_id,
            kind=kind,
            args=tuple(args),
            status="error",
            inputs=(),
            detail=f"unsupported make probe kind: {kind!r}",
        )
    cmd_args = ("OFFLINE=1", f"PROFILE={profile}", *args, target)
    cmd = ["make", "-s", "--no-print-directory", "-C", str(root), *cmd_args]
    run_fn = subprocess.run if runner is None else runner
    probe_env = sanitize_env(env)
    try:
        proc = run_fn(
            cmd,
            capture_output=True,
            text=True,
            env=probe_env,
            timeout=timeout,
        )
    except subprocess.TimeoutExpired:
        return ProbeResult(
            id=probe_id,
            kind=kind,
            args=tuple(args),
            status="error",
            inputs=(),
            detail=f"probe timed out after {timeout}s",
        )
    except OSError as exc:
        return ProbeResult(
            id=probe_id,
            kind=kind,
            args=tuple(args),
            status="error",
            inputs=(),
            detail=f"failed to execute make: {exc}",
        )

    if proc.returncode != 0:
        err = (proc.stderr or proc.stdout or "").strip().splitlines()
        msg = err[-1] if err else f"exit code {proc.returncode}"
        return ProbeResult(
            id=probe_id,
            kind=kind,
            args=tuple(args),
            status="error",
            inputs=(),
            detail=f"make failed ({proc.returncode}): {msg}",
        )

    try:
        inputs = _parse_probe_stdout(root, kind, proc.stdout)
    except ValueError as exc:
        return ProbeResult(
            id=probe_id,
            kind=kind,
            args=tuple(args),
            status="error",
            inputs=(),
            detail=str(exc),
        )

    return ProbeResult(
        id=probe_id,
        kind=kind,
        args=tuple(args),
        status="ok",
        inputs=inputs,
        detail="",
    )


def _check_image_set_support(
    root: Path,
    set_name: str,
    arch: str,
) -> tuple[str, str]:
    """Return ('ok', '') or ('not_applicable', reason) or ('error', reason)."""
    recipes_dir = root / "config" / "packages"
    set_dir = root / "config" / "image-sets"
    ext_path = recipes_dir / "external.json"
    try:
        recipes = native.load_native_recipes(recipes_dir)
        external = native.load_external_config(ext_path if ext_path.is_file() else None)
        roots = native.load_set_roots(set_name, set_dir)
        available = native.available_packages(recipes, external, arch)
        native.select_closure(roots, available)
        return "ok", ""
    except NativeError as exc:
        msg = str(exc)
        # Distinguish explicit arch-only exclusion from genuine resolution errors.
        other_arches = [a for a in native.ARCHES if a != arch]
        for other in other_arches:
            try:
                recipes = native.load_native_recipes(recipes_dir)
                external = native.load_external_config(ext_path if ext_path.is_file() else None)
                roots = native.load_set_roots(set_name, set_dir)
                other_avail = native.available_packages(recipes, external, other)
                native.select_closure(roots, other_avail)
                return "not_applicable", f"image set {set_name!r} only supported on {other}"
            except NativeError:
                continue
        return "error", msg


def _read_manifest_blob(files: list[Path]) -> str:
    """Read build manifests/catalogs (Makefile, *.mk, *.json) into one search buffer."""
    chunks: list[str] = []
    for path in files:
        if path.name != "Makefile" and path.suffix not in (".mk", ".json"):
            raise ValueError(f"refusing to scan non-manifest file: {path}")
        chunks.append(path.read_text(encoding="utf-8", errors="replace"))
    return "\n".join(chunks)


def run_reference_probe(root: Path, spec: dict[str, Any]) -> ProbeResult:
    """Match tracked .c/.S filenames under scope_dir against declared manifests."""
    root = Path(root).resolve()
    probe_id = spec["id"]
    kind = spec["kind"]
    scope_dir = spec["scope_dir"].rstrip("/")
    manifests = list(spec.get("manifests", []))
    matched_files: list[Path] = []
    missing_patterns: list[str] = []
    for pat in manifests:
        hits = sorted(p for p in root.glob(pat) if p.is_file())
        if not hits:
            missing_patterns.append(pat)
        else:
            matched_files.extend(hits)
    if missing_patterns:
        return ProbeResult(
            id=probe_id,
            kind=kind,
            args=(),
            status="error",
            inputs=(),
            detail=f"missing manifest(s): {', '.join(missing_patterns)}",
        )
    scope_path = root / scope_dir
    if not scope_path.is_dir():
        return ProbeResult(
            id=probe_id,
            kind=kind,
            args=(),
            status="error",
            inputs=(),
            detail=f"missing scope directory: {scope_dir}",
        )
    try:
        blob = _read_manifest_blob(matched_files)
    except ValueError as exc:
        return ProbeResult(
            id=probe_id,
            kind=kind,
            args=(),
            status="error",
            inputs=(),
            detail=str(exc),
        )
    used: list[str] = []
    for src in sorted(scope_path.rglob("*")):
        if not src.is_file() or src.suffix not in (".c", ".S"):
            continue
        if src.name in blob:
            used.append(src.relative_to(root).as_posix())
    return ProbeResult(
        id=probe_id,
        kind=kind,
        args=(),
        status="ok",
        inputs=tuple(used),
        detail=f"reference scan across {len(matched_files)} manifest(s)",
    )


def collect(
    root: Path,
    *,
    timeout: int = DEFAULT_TIMEOUT,
    runner: Callable[..., subprocess.CompletedProcess[str]] | None = None,
) -> list[ProbeResult]:
    """Collect image, kernel, and direct-consumer probe results across the matrix."""
    root = Path(root).resolve()
    cfg = load_probe_config(root)
    results: list[ProbeResult] = []
    profiles = cfg.get("profiles", [])

    # 1. Enumerate all managed config/image-sets/*.json across declared profiles.
    set_dir = root / "config" / "image-sets"
    if set_dir.is_dir():
        for set_path in sorted(set_dir.glob("*.json")):
            set_name = set_path.stem
            for prof in profiles:
                prof_name = prof["name"]
                arch = prof["arch"]
                probe_id = f"image:{prof_name}:set:{set_name}"
                args = [f"IMAGE_SET={set_name}"]
                status, detail = _check_image_set_support(root, set_name, arch)
                if status != "ok":
                    results.append(
                        ProbeResult(
                            id=probe_id,
                            kind="image",
                            args=tuple(args),
                            status=status,
                            inputs=(),
                            detail=detail,
                        )
                    )
                    continue
                results.append(
                    run_make_probe(
                        root,
                        probe_id=probe_id,
                        kind="image",
                        profile=prof_name,
                        args=args,
                        timeout=timeout,
                        runner=runner,
                    )
                )

    # 2. Image variant probes from config/debt-probes.json.
    for variant in cfg.get("image_variants", []):
        var_id = variant["id"]
        var_args = list(variant.get("args", []))
        for prof_name in variant.get("profiles", []):
            probe_id = f"image:{prof_name}:variant:{var_id}"
            results.append(
                run_make_probe(
                    root,
                    probe_id=probe_id,
                    kind="image",
                    profile=prof_name,
                    args=var_args,
                    timeout=timeout,
                    runner=runner,
                )
            )

    # 3. Source variant probes from config/debt-probes.json.
    for kind, cfg_key in (
        ("kernel", "kernel_variants"),
        ("boot", "boot_variants"),
        ("libc", "libc_variants"),
        ("user", "user_variants"),
    ):
        for variant in cfg.get(cfg_key, []):
            var_id = variant["id"]
            var_args = list(variant.get("args", []))
            for prof_name in variant.get("profiles", []):
                probe_id = f"{kind}:{prof_name}:variant:{var_id}"
                results.append(
                    run_make_probe(
                        root,
                        probe_id=probe_id,
                        kind=kind,
                        profile=prof_name,
                        args=var_args,
                        timeout=timeout,
                        runner=runner,
                    )
                )

    # 3b. Manifest reference probes for host/runtime directories.
    for ref_probe in cfg.get("reference_probes", []):
        results.append(run_reference_probe(root, ref_probe))

    # 4. Direct consumers outside Make (e.g. QEMU test runners).
    for consumer in cfg.get("direct_consumers", []):
        cid = consumer["id"]
        kind = consumer["kind"]
        inputs = tuple(sorted(consumer.get("inputs", [])))
        consumer_path = consumer.get("consumer", "")
        missing = [p for p in inputs if not (root / p).is_file()]
        if missing:
            results.append(
                ProbeResult(
                    id=cid,
                    kind=kind,
                    args=(),
                    status="error",
                    inputs=inputs,
                    detail=f"missing template for consumer {consumer_path}: {', '.join(missing)}",
                )
            )
        else:
            results.append(
                ProbeResult(
                    id=cid,
                    kind=kind,
                    args=(),
                    status="ok",
                    inputs=inputs,
                    detail=f"direct consumer: {consumer_path}",
                )
            )

    return sorted(results, key=lambda r: r.id)
