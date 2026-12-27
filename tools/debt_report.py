#!/usr/bin/env python3
"""Generate Markdown and JSON stale code/config debt reports."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import subprocess
import sys
import tempfile
from datetime import date, datetime, timezone
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools import debt_check, debt_probes  # noqa: E402
from tools.debt_check import DebtInputError, Finding  # noqa: E402
from tools.debt_probes import ProbeResult  # noqa: E402

SCHEMA_VERSION = 1


def _git_revision(root: Path) -> dict[str, Any]:
    sha_proc = subprocess.run(
        ["git", "rev-parse", "HEAD"],
        cwd=root,
        capture_output=True,
        text=True,
    )
    sha = sha_proc.stdout.strip() if sha_proc.returncode == 0 else "unknown"
    status_proc = subprocess.run(
        ["git", "status", "--porcelain", "--untracked-files=no"],
        cwd=root,
        capture_output=True,
        text=True,
    )
    dirty = bool(status_proc.stdout.strip()) if status_proc.returncode == 0 else True
    return {"sha": sha, "dirty": dirty}


def _coverage_signature(probe_list: list[ProbeResult]) -> str:
    canonical = [
        {
            "id": p.id,
            "kind": p.kind,
            "args": list(p.args),
            "status": p.status,
        }
        for p in sorted(probe_list, key=lambda item: item.id)
    ]
    payload = json.dumps(
        {"schema_version": SCHEMA_VERSION, "probes": canonical},
        sort_keys=True,
        separators=(",", ":"),
    ).encode("utf-8")
    return hashlib.sha256(payload).hexdigest()


INVENTORY_RULES: tuple[tuple[str, str], ...] = (
    ("image", "inittab-unused"),
    ("kernel", "kernel-source-unused"),
    ("boot", "boot-source-unused"),
    ("libc", "libc-source-unused"),
    ("user", "user-source-unused"),
    ("runtime", "runtime-source-unused"),
    ("hosttests", "hosttests-source-unused"),
)


def _managed_inventory(tracked: set[str], kind: str) -> list[str]:
    if kind == "image":
        return sorted(p for p in tracked if p.startswith("config/inittab."))
    if kind in ("kernel", "boot", "libc", "user", "runtime", "hosttests"):
        prefix = f"{kind}/"
        return sorted(
            p
            for p in tracked
            if p.startswith(prefix) and (p.endswith(".c") or p.endswith(".S"))
        )
    return []


def _compare_reports(
    current_candidates: list[dict[str, Any]],
    current_sig: str,
    current_complete: bool,
    current_dirty: bool,
    previous: dict[str, Any] | None,
    previous_error: str | None = None,
) -> dict[str, Any]:
    if previous_error is not None:
        return {
            "status": "unreadable",
            "new": [],
            "resolved": [],
            "repeated": [],
            "preserved_previous_candidates": False,
            "detail": previous_error,
        }
    if previous is None:
        return {
            "status": "none",
            "new": [],
            "resolved": [],
            "repeated": [],
            "preserved_previous_candidates": False,
            "detail": "no previous report supplied",
        }
    if not isinstance(previous, dict) or previous.get("schema_version") != SCHEMA_VERSION:
        return {
            "status": "incompatible",
            "new": [],
            "resolved": [],
            "repeated": [],
            "preserved_previous_candidates": False,
            "detail": f"previous schema_version {previous.get('schema_version')!r} != {SCHEMA_VERSION}",
        }
    prev_cov = previous.get("coverage")
    prev_rev = previous.get("revision")
    prev_cands = previous.get("candidates")
    if not isinstance(prev_cov, dict) or not isinstance(prev_rev, dict) or not isinstance(prev_cands, list):
        return {
            "status": "incompatible",
            "new": [],
            "resolved": [],
            "repeated": [],
            "preserved_previous_candidates": False,
            "detail": "previous report is missing coverage, revision, or candidates",
        }

    prev_sig = prev_cov.get("signature")
    prev_complete = bool(prev_cov.get("complete"))
    prev_dirty = bool(prev_rev.get("dirty"))

    if not current_complete or not prev_complete or current_sig != prev_sig:
        reasons: list[str] = []
        if not current_complete:
            reasons.append("current collection incomplete")
        if not prev_complete:
            reasons.append("previous collection incomplete")
        if current_sig != prev_sig:
            reasons.append("coverage signature changed")
        return {
            "status": "incomplete",
            "new": [],
            "resolved": [],
            "repeated": [],
            "preserved_previous_candidates": True,
            "previous_candidate_ids": sorted(
                c["id"] for c in prev_cands if isinstance(c, dict) and isinstance(c.get("id"), str)
            ),
            "detail": "; ".join(reasons),
        }

    if current_dirty or prev_dirty:
        return {
            "status": "dirty",
            "new": [],
            "resolved": [],
            "repeated": [],
            "preserved_previous_candidates": True,
            "previous_candidate_ids": sorted(
                c["id"] for c in prev_cands if isinstance(c, dict) and isinstance(c.get("id"), str)
            ),
            "detail": "comparison requires clean checkouts on both revisions",
        }

    curr_ids = {c["id"] for c in current_candidates}
    prev_ids = {c["id"] for c in prev_cands if isinstance(c, dict) and isinstance(c.get("id"), str)}
    return {
        "status": "comparable",
        "new": sorted(curr_ids - prev_ids),
        "resolved": sorted(prev_ids - curr_ids),
        "repeated": sorted(curr_ids & prev_ids),
        "preserved_previous_candidates": False,
        "detail": "",
    }


def build_report(
    root: Path,
    today: date,
    previous: dict[str, Any] | None = None,
    *,
    probes: list[ProbeResult] | None = None,
    previous_error: str | None = None,
) -> dict[str, Any]:
    """Build the canonical debt report dictionary for root at today."""
    root = Path(root).resolve()
    revision = _git_revision(root)
    tracked = debt_check.tracked_working_tree_paths(root)
    cfg_findings = debt_check.config_findings(root, tracked)
    retirements = debt_check.read_retirements(root, tracked)
    probe_cfg = debt_probes.load_probe_config(root) if (root / debt_probes.PROBES_CONFIG_REL).is_file() else {}
    coverage_gaps = list(probe_cfg.get("coverage_gaps", []))

    probe_list = (
        sorted(probes, key=lambda p: p.id)
        if probes is not None
        else debt_probes.collect(root)
    )

    findings_map: dict[tuple[str, str, str, str], Finding] = {
        f.identity(): f for f in cfg_findings
    }
    all_kinds = tuple(k for k, _ in INVENTORY_RULES)
    used_by_kind: dict[str, set[str]] = {k: set() for k in all_kinds}
    checked_by_kind: dict[str, list[str]] = {k: [] for k in all_kinds}
    insufficient_kinds: set[str] = set()
    errors: list[dict[str, str]] = []

    for p in probe_list:
        if p.kind in checked_by_kind and p.status == "ok":
            checked_by_kind[p.kind].append(p.id)
        if p.status == "error":
            insufficient_kinds.add(p.kind)
            errors.append({"probe_id": p.id, "kind": p.kind, "detail": p.detail})
            continue
        if p.status == "ok":
            used_by_kind.setdefault(p.kind, set()).update(p.inputs)
            if p.kind == "image":
                for inp in p.inputs:
                    if not inp.startswith("/") and not (root / inp).is_file():
                        f = Finding(
                            rule="inittab-template-missing",
                            object=p.id,
                            reference=inp,
                            scope="image",
                            location=p.id,
                        )
                        findings_map[f.identity()] = f

    candidates: list[dict[str, Any]] = []
    for kind, rule in INVENTORY_RULES:
        if kind in insufficient_kinds:
            continue
        inventory = _managed_inventory(tracked, kind)
        used = used_by_kind.get(kind, set())
        checked = sorted(checked_by_kind.get(kind, []))
        if not checked:
            continue
        for rel in inventory:
            if rel in used:
                continue
            candidates.append(
                {
                    "id": f"{rule}:{rel}",
                    "rule": rule,
                    "kind": kind,
                    "object": rel,
                    "checked_probes": checked,
                }
            )
    candidates.sort(key=lambda item: item["id"])

    due = [r.to_dict() for r in retirements if r.review_by <= today]
    due.sort(key=lambda item: (item["review_by"], item["id"]))

    sig = _coverage_signature(probe_list)
    complete = len(errors) == 0
    comparison = _compare_reports(
        candidates,
        sig,
        complete,
        bool(revision["dirty"]),
        previous,
        previous_error=previous_error,
    )

    return {
        "schema_version": SCHEMA_VERSION,
        "revision": revision,
        "date_utc": today.isoformat(),
        "coverage": {
            "signature": sig,
            "complete": complete,
            "insufficient_kinds": sorted(insufficient_kinds),
            "errors": errors,
            "probes": [p.to_dict() for p in probe_list],
        },
        "coverage_gaps": coverage_gaps,
        "findings": [findings_map[k].to_dict() for k in sorted(findings_map)],
        "retirements_due": due,
        "candidates": candidates,
        "comparison": comparison,
    }


def render_markdown(report: dict[str, Any]) -> str:
    rev = report["revision"]
    cov = report["coverage"]
    cmp_info = report["comparison"]
    lines = [
        "# OS01 Stale Code & Config Debt Report",
        "",
        f"- **Date (UTC):** {report['date_utc']}",
        f"- **Revision:** `{rev['sha']}` (dirty={rev['dirty']})",
        f"- **Coverage:** complete={cov['complete']} (probes={len(cov['probes'])}, errors={len(cov['errors'])})",
        f"- **Comparison:** `{cmp_info['status']}`" + (f" ({cmp_info['detail']})" if cmp_info.get("detail") else ""),
        "",
    ]

    if cov["errors"]:
        lines.append("## Collection Errors")
        lines.append("")
        for err in cov["errors"]:
            lines.append(f"- `{err['probe_id']}` ({err['kind']}): {err['detail']}")
        lines.append("")

    if cov["insufficient_kinds"]:
        lines.append(f"- **Insufficient evidence kinds:** {', '.join(cov['insufficient_kinds'])}")
        lines.append("")

    lines.append(f"## Deterministic Findings ({len(report['findings'])})")
    lines.append("")
    if report["findings"]:
        for f in report["findings"]:
            lines.append(
                f"- `{f['rule']}` [{f['scope']}] `{f['object']}` -> `{f['reference']}` ({f['location']})"
            )
    else:
        lines.append("- None.")
    lines.append("")

    lines.append(f"## Retirements Due ({len(report['retirements_due'])})")
    lines.append("")
    if report["retirements_due"]:
        for r in report["retirements_due"]:
            target = r["target"]["path"]
            if r["target"].get("member"):
                target += "#" + ".".join(r["target"]["member"])
            lines.append(
                f"- `{r['id']}` (due {r['review_by']}, owner `{r['owner']}`): `{target}` — {r['reason']}"
            )
    else:
        lines.append("- None.")
    lines.append("")

    lines.append(f"## Unused Candidates ({len(report['candidates'])})")
    lines.append("")
    if report["candidates"]:
        for c in report["candidates"]:
            lines.append(f"- `{c['id']}` ({len(c['checked_probes'])} probes)")
    else:
        lines.append("- None.")
    lines.append("")

    if cmp_info["status"] == "comparable":
        lines.append("## Delta vs Previous Report")
        lines.append("")
        lines.append(f"- **New:** {len(cmp_info['new'])}")
        lines.append(f"- **Resolved:** {len(cmp_info['resolved'])}")
        lines.append(f"- **Repeated:** {len(cmp_info['repeated'])}")
        lines.append("")

    lines.append("## Coverage Gaps")
    lines.append("")
    for gap in report["coverage_gaps"]:
        lines.append(f"- {gap}")
    lines.append("")
    return "\n".join(lines)


def _atomic_write(path: Path, content: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=f".{path.name}.", dir=path.parent)
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as fp:
            fp.write(content)
        os.replace(tmp_name, path)
    except Exception:
        try:
            os.unlink(tmp_name)
        except OSError:
            pass
        raise


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--root", type=Path, default=ROOT)
    ap.add_argument("--output", type=Path, default=Path("build/debt"))
    ap.add_argument("--previous", type=Path, default=None)
    args = ap.parse_args(argv)

    root = args.root.resolve()
    out_dir = args.output
    today = datetime.now(timezone.utc).date()

    previous: dict[str, Any] | None = None
    previous_error: str | None = None
    if args.previous is not None:
        try:
            previous = json.loads(args.previous.read_text(encoding="utf-8"))
        except (OSError, ValueError) as exc:
            previous_error = f"cannot read previous report {args.previous}: {exc}"

    try:
        report = build_report(root, today=today, previous=previous, previous_error=previous_error)
    except DebtInputError as exc:
        print(f"debt-report: ERROR: {exc}", file=sys.stderr)
        return 2

    _atomic_write(out_dir / "report.json", json.dumps(report, indent=2, sort_keys=True) + "\n")
    _atomic_write(out_dir / "report.md", render_markdown(report))

    if previous_error is not None:
        print(f"debt-report: ERROR: {previous_error}", file=sys.stderr)
        return 2
    if not report["coverage"]["complete"]:
        print(
            f"debt-report: ERROR: {len(report['coverage']['errors'])} probe error(s); report saved to {out_dir}",
            file=sys.stderr,
        )
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
