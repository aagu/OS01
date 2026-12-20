#!/usr/bin/env python3
"""Unit and CLI tests for tools/debt_report.py."""

from __future__ import annotations

import json
import subprocess
import sys
import tempfile
import unittest
from datetime import date
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))


def _git(repo: Path, *args: str) -> str:
    proc = subprocess.run(
        ["git", *args],
        cwd=repo,
        check=True,
        capture_output=True,
        text=True,
    )
    return proc.stdout.strip()


def _init_repo(repo: Path) -> None:
    _git(repo, "init")
    _git(repo, "config", "user.email", "test@example.com")
    _git(repo, "config", "user.name", "Test User")


def _write(path: Path, content: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(content, encoding="utf-8")


def _write_json(path: Path, data: object) -> None:
    _write(path, json.dumps(data, indent=2) + "\n")


class DebtReportTests(unittest.TestCase):
    def _make_repo(self, repo: Path) -> None:
        _init_repo(repo)
        _write_json(repo / "config" / "packages" / "external.json", {"format": 1, "packages": {}})
        _write_json(
            repo / "config" / "packages" / "base-files" / "recipe.json",
            {
                "name": "base-files",
                "version": "1.0.0",
                "revision": 1,
                "license": "MIT",
                "description": "base",
                "files": [
                    {"path": "/etc/inittab", "from": "source/config/inittab.used", "mode": "0644"}
                ],
            },
        )
        _write_json(repo / "config" / "image-sets" / "base.json", {"roots": ["base-files"]})
        _write_json(
            repo / "config" / "debt-probes.json",
            {
                "schema_version": 1,
                "profiles": [{"name": "x86_64-clang", "arch": "x86_64"}],
                "image_variants": [],
                "kernel_variants": [],
                "direct_consumers": [],
                "coverage_gaps": ["hardware not probed"],
            },
        )
        _write_json(
            repo / "config" / "retirements.json",
            {
                "schema_version": 1,
                "retirements": [
                    {
                        "id": "due-today",
                        "target": {"path": "config/inittab.unused"},
                        "owner": "owner",
                        "reason": "old",
                        "review_by": "2026-12-20",
                        "exit_condition": "remove",
                        "tracking": "docs/roadmap.md",
                    },
                    {
                        "id": "due-later",
                        "target": {"path": "config/inittab.used"},
                        "owner": "owner",
                        "reason": "future",
                        "review_by": "2027-01-01",
                        "exit_condition": "later",
                        "tracking": "docs/roadmap.md",
                    },
                ],
            },
        )
        _write(repo / "config" / "inittab.used", "# used\n")
        _write(repo / "config" / "inittab.direct", "# direct\n")
        _write(repo / "config" / "inittab.unused", "# unused\n")
        _write(repo / "kernel" / "arch" / "x86_64" / "trampoline.S", "// tramp\n")
        _write(repo / "kernel" / "core" / "unused.c", "// unused\n")
        _git(repo, "add", ".")
        _git(repo, "commit", "-m", "initial")

    def test_order_invariance_and_due_retirements_and_direct_exclusion(self) -> None:
        from tools.debt_probes import ProbeResult
        from tools.debt_report import build_report

        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            self._make_repo(repo)
            p1 = ProbeResult(
                id="image:x86:default",
                kind="image",
                args=(),
                status="ok",
                inputs=("config/inittab.used",),
            )
            p2 = ProbeResult(
                id="direct:res",
                kind="image",
                args=(),
                status="ok",
                inputs=("config/inittab.direct",),
            )
            p3 = ProbeResult(
                id="kernel:x86:default",
                kind="kernel",
                args=(),
                status="ok",
                inputs=("kernel/arch/x86_64/trampoline.S",),
            )

            r_a = build_report(repo, today=date(2026, 12, 20), previous=None, probes=[p1, p2, p3])
            r_b = build_report(repo, today=date(2026, 12, 20), previous=None, probes=[p3, p2, p1])

            self.assertEqual(r_a["candidates"], r_b["candidates"])
            cand_paths = [c["object"] for c in r_a["candidates"]]
            self.assertEqual(cand_paths, ["config/inittab.unused", "kernel/core/unused.c"])
            self.assertEqual([r["id"] for r in r_a["retirements_due"]], ["due-today"])
            self.assertFalse(r_a["revision"]["dirty"])

    def test_missing_selected_template_becomes_finding(self) -> None:
        from tools.debt_probes import ProbeResult
        from tools.debt_report import build_report

        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            self._make_repo(repo)
            p_missing = ProbeResult(
                id="image:x86:bad",
                kind="image",
                args=(),
                status="ok",
                inputs=("config/inittab.gone",),
            )
            p_kernel = ProbeResult(
                id="kernel:x86:default",
                kind="kernel",
                args=(),
                status="ok",
                inputs=("kernel/arch/x86_64/trampoline.S",),
            )
            report = build_report(repo, today=date(2026, 12, 20), previous=None, probes=[p_missing, p_kernel])
            rules = [f["rule"] for f in report["findings"]]
            self.assertIn("inittab-template-missing", rules)

    def test_incomplete_report_preserves_comparison_state(self) -> None:
        from tools.debt_probes import ProbeResult
        from tools.debt_report import build_report

        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            self._make_repo(repo)
            p_img_ok = ProbeResult(
                id="image:x86:default",
                kind="image",
                args=(),
                status="ok",
                inputs=("config/inittab.used", "config/inittab.direct"),
            )
            p_kern_ok = ProbeResult(
                id="kernel:x86:default",
                kind="kernel",
                args=(),
                status="ok",
                inputs=("kernel/arch/x86_64/trampoline.S",),
            )
            p_kern_err = ProbeResult(
                id="kernel:x86:default",
                kind="kernel",
                args=(),
                status="error",
                inputs=(),
                detail="make timed out",
            )

            prev = build_report(repo, today=date(2026, 12, 20), previous=None, probes=[p_img_ok, p_kern_ok])
            curr = build_report(repo, today=date(2026, 12, 20), previous=prev, probes=[p_img_ok, p_kern_err])

            self.assertFalse(curr["coverage"]["complete"])
            self.assertIn("kernel", curr["coverage"]["insufficient_kinds"])
            # Image candidates are still delivered even though kernel failed
            self.assertEqual([c["object"] for c in curr["candidates"]], ["config/inittab.unused"])
            self.assertEqual(curr["comparison"]["status"], "incomplete")
            self.assertEqual(curr["comparison"]["resolved"], [])
            # Previous candidates preserved in comparison
            self.assertTrue(curr["comparison"]["preserved_previous_candidates"])

    def test_incompatible_previous_report(self) -> None:
        from tools.debt_probes import ProbeResult
        from tools.debt_report import build_report

        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            self._make_repo(repo)
            p = ProbeResult(id="image:x86:default", kind="image", args=(), status="ok", inputs=("config/inittab.used",))
            curr = build_report(repo, today=date(2026, 12, 20), previous={"schema_version": 999}, probes=[p])
            self.assertEqual(curr["comparison"]["status"], "incompatible")

    def test_cli_unreadable_previous_writes_artifacts_and_exits_2(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            out_dir = repo / "out"
            self._make_repo(repo)
            bad_prev = repo / "bad-prev.json"
            bad_prev.write_text("{invalid json\n", encoding="utf-8")
            proc = subprocess.run(
                [
                    sys.executable,
                    str(ROOT / "tools" / "debt_report.py"),
                    "--root",
                    str(repo),
                    "--output",
                    str(out_dir),
                    "--previous",
                    str(bad_prev),
                ],
                capture_output=True,
                text=True,
            )
            self.assertEqual(proc.returncode, 2, proc.stderr)
            self.assertTrue((out_dir / "report.json").is_file())
            self.assertTrue((out_dir / "report.md").is_file())
            data = json.loads((out_dir / "report.json").read_text(encoding="utf-8"))
            self.assertEqual(data["comparison"]["status"], "unreadable")
            self.assertIn(str(bad_prev), data["comparison"]["detail"])


if __name__ == "__main__":
    unittest.main()
