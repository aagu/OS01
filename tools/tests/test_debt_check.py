#!/usr/bin/env python3
"""Unit and integration tests for tools/debt_check.py."""

from __future__ import annotations

import json
import os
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


def _init_git_repo(repo: Path) -> None:
    _git(repo, "init")
    _git(repo, "config", "user.email", "test@example.com")
    _git(repo, "config", "user.name", "Test User")


def _write_json(path: Path, data: object) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")


def _minimal_recipe(
    name: str,
    files: list[dict],
    *,
    only_arch: list[str] | None = None,
    depends: list[str] | None = None,
) -> dict:
    recipe: dict = {
        "name": name,
        "version": "1.0.0",
        "revision": 1,
        "license": "MIT",
        "description": f"Test package {name}",
        "files": files,
    }
    if only_arch is not None:
        recipe["only_arch"] = only_arch
    if depends is not None:
        recipe["depends"] = depends
    return recipe


def _minimal_retirements(records: list[dict] | None = None) -> dict:
    return {
        "schema_version": 1,
        "retirements": records if records is not None else [],
    }


def _valid_retirement(
    rec_id: str = "ret-1",
    target: dict | None = None,
    review_by: str = "2027-01-15",
) -> dict:
    return {
        "id": rec_id,
        "target": target if target is not None else {"path": "config/image-sets/base.json"},
        "owner": "maintainer",
        "reason": "temporary compatibility",
        "review_by": review_by,
        "exit_condition": "all callers migrated",
        "tracking": "docs/roadmap.md",
    }


def _run_cli(*args: str, cwd: Path | None = None) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [sys.executable, str(ROOT / "tools" / "debt_check.py"), *args],
        cwd=cwd or ROOT,
        capture_output=True,
        text=True,
    )


class DebtCheckUnitTests(unittest.TestCase):
    def _make_base_repo(self, td: Path) -> Path:
        _write_json(
            td / "config" / "packages" / "external.json",
            {"format": 1, "packages": {"ext-shell": {"package": "busybox"}}},
        )
        _write_json(
            td / "config" / "packages" / "base-files" / "recipe.json",
            _minimal_recipe(
                "base-files",
                [
                    {
                        "path": "/etc/good.conf",
                        "from": "source/config/good.conf",
                        "mode": "0644",
                    },
                    {
                        "path": "/bin/gen",
                        "from": "artifact/gen.elf",
                        "mode": "0755",
                    },
                    {
                        "path": "/lib/libc.a",
                        "from": "sysroot/lib/libc.a",
                        "mode": "0644",
                    },
                ],
            ),
        )
        good_file = td / "config" / "good.conf"
        good_file.parent.mkdir(parents=True, exist_ok=True)
        good_file.write_text("ok\n", encoding="utf-8")
        _write_json(
            td / "config" / "image-sets" / "base.json",
            {"roots": ["base-files", "ext-shell"]},
        )
        _write_json(td / "config" / "retirements.json", _minimal_retirements())
        return td

    def test_valid_generated_and_external_inputs_pass(self) -> None:
        from tools.debt_check import config_findings

        with tempfile.TemporaryDirectory() as tmp:
            repo = self._make_base_repo(Path(tmp))
            tracked = {
                "config/packages/external.json",
                "config/packages/base-files/recipe.json",
                "config/good.conf",
                "config/image-sets/base.json",
                "config/retirements.json",
            }
            self.assertEqual(config_findings(repo, tracked), [])

    def test_unknown_image_set_root_package(self) -> None:
        from tools.debt_check import config_findings

        with tempfile.TemporaryDirectory() as tmp:
            repo = self._make_base_repo(Path(tmp))
            _write_json(
                repo / "config" / "image-sets" / "bad.json",
                {"roots": ["base-files", "nonexistent-pkg"]},
            )
            tracked = {
                "config/packages/external.json",
                "config/packages/base-files/recipe.json",
                "config/good.conf",
                "config/image-sets/base.json",
                "config/image-sets/bad.json",
                "config/retirements.json",
            }
            findings = config_findings(repo, tracked)
            self.assertEqual(len(findings), 1)
            f = findings[0]
            self.assertEqual(f.rule, "image-root-unknown")
            self.assertEqual(f.reference, "nonexistent-pkg")
            self.assertEqual(f.scope, "all")
            self.assertEqual(f.object, "config/image-sets/bad.json")

    def test_recipe_order_change_preserves_identity(self) -> None:
        from tools.debt_check import config_findings

        with tempfile.TemporaryDirectory() as tmp:
            repo = self._make_base_repo(Path(tmp))
            entry_a = {"path": "/etc/a.conf", "from": "source/config/a.conf", "mode": "0644"}
            entry_b = {"path": "/etc/b.conf", "from": "source/config/b.conf", "mode": "0644"}
            tracked = {
                "config/packages/external.json",
                "config/packages/base-files/recipe.json",
                "config/good.conf",
                "config/image-sets/base.json",
                "config/retirements.json",
            }

            _write_json(
                repo / "config" / "packages" / "base-files" / "recipe.json",
                _minimal_recipe("base-files", [entry_a, entry_b]),
            )
            keys_1 = {f.identity() for f in config_findings(repo, tracked)}

            _write_json(
                repo / "config" / "packages" / "base-files" / "recipe.json",
                _minimal_recipe("base-files", [entry_b, entry_a]),
            )
            keys_2 = {f.identity() for f in config_findings(repo, tracked)}
            self.assertEqual(keys_1, keys_2)
            self.assertEqual(len(keys_1), 4)  # 2 files x 2 arches

    def test_untracked_or_directory_or_symlink_escape_source_fails(self) -> None:
        from tools.debt_check import config_findings

        with tempfile.TemporaryDirectory() as tmp:
            repo = self._make_base_repo(Path(tmp))
            (repo / "config" / "untracked.conf").write_text("hi\n", encoding="utf-8")
            (repo / "config" / "adir").mkdir()
            outside = Path(tmp) / "outside.conf"
            # Put outside file in parent dir of a nested repo root
            nested = repo / "repo"
            nested.mkdir()
            self._make_base_repo(nested)
            (nested / "config" / "untracked.conf").write_text("hi\n", encoding="utf-8")
            (nested / "config" / "adir").mkdir()
            outside = repo / "outside.conf"
            outside.write_text("secret\n", encoding="utf-8")
            (nested / "config" / "escape.conf").symlink_to(outside)

            _write_json(
                nested / "config" / "packages" / "base-files" / "recipe.json",
                _minimal_recipe(
                    "base-files",
                    [
                        {"path": "/etc/untracked.conf", "from": "source/config/untracked.conf", "mode": "0644"},
                        {"path": "/etc/adir", "from": "source/config/adir", "mode": "0644"},
                        {"path": "/etc/escape.conf", "from": "source/config/escape.conf", "mode": "0644"},
                    ],
                    only_arch=["x86_64"],
                ),
            )
            tracked = {
                "config/packages/external.json",
                "config/packages/base-files/recipe.json",
                "config/good.conf",
                "config/adir",
                "config/escape.conf",
                "config/image-sets/base.json",
                "config/retirements.json",
            }
            findings = config_findings(nested, tracked)
            refs = sorted(f.reference for f in findings)
            self.assertEqual(
                refs,
                ["config/adir", "config/escape.conf", "config/untracked.conf"],
            )

    def test_valid_retirement_and_json_member_target(self) -> None:
        from tools.debt_check import read_retirements

        with tempfile.TemporaryDirectory() as tmp:
            repo = self._make_base_repo(Path(tmp))
            rec = _valid_retirement(
                target={"path": "config/image-sets/base.json", "member": ["roots"]},
                review_by="2027-02-28",
            )
            _write_json(repo / "config" / "retirements.json", _minimal_retirements([rec]))
            tracked = {
                "config/image-sets/base.json",
                "config/retirements.json",
            }
            items = read_retirements(repo, tracked)
            self.assertEqual(len(items), 1)
            self.assertEqual(items[0].id, "ret-1")
            self.assertEqual(items[0].review_by, date(2027, 2, 28))

    def test_retirement_validation_errors(self) -> None:
        from tools.debt_check import DebtInputError, read_retirements

        tracked = {"config/image-sets/base.json", "config/retirements.json"}

        cases = [
            ("duplicate id", [_valid_retirement("dup"), _valid_retirement("dup")]),
            ("missing target path", [_valid_retirement(target={"path": "config/missing.json"})]),
            ("missing json member", [_valid_retirement(target={"path": "config/image-sets/base.json", "member": ["nope"]})]),
            ("invalid date format", [_valid_retirement(review_by="2027-1-5")]),
            ("impossible date", [_valid_retirement(review_by="2027-02-29")]),
            ("empty reason", [{**_valid_retirement(), "reason": "   "}]),
            ("escape path", [_valid_retirement(target={"path": "../etc/passwd"})]),
        ]
        for label, records in cases:
            with self.subTest(label=label), tempfile.TemporaryDirectory() as tmp:
                repo = self._make_base_repo(Path(tmp))
                _write_json(repo / "config" / "retirements.json", _minimal_retirements(records))
                with self.assertRaises(DebtInputError):
                    read_retirements(repo, tracked)

    def test_invalid_retirement_json_exits_2(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            _init_git_repo(repo)
            self._make_base_repo(repo)
            (repo / "config" / "retirements.json").write_text("{not-json\n", encoding="utf-8")
            _git(repo, "add", ".")
            _git(repo, "commit", "-m", "bad json")
            proc = _run_cli("--root", str(repo))
            self.assertEqual(proc.returncode, 2, proc.stderr)


class DebtCheckGitIntegrationTests(unittest.TestCase):
    def _create_repo_with_missing_x86_source(self, repo: Path) -> str:
        _init_git_repo(repo)
        _write_json(
            repo / "config" / "packages" / "external.json",
            {"format": 1, "packages": {}},
        )
        _write_json(
            repo / "config" / "packages" / "pkg-a" / "recipe.json",
            _minimal_recipe(
                "pkg-a",
                [
                    {
                        "path": "/etc/shared.conf",
                        "from": "source/config/shared.conf",
                        "mode": "0644",
                        "arches": ["x86_64"],
                    }
                ],
            ),
        )
        _write_json(
            repo / "config" / "image-sets" / "base.json",
            {"roots": ["pkg-a"]},
        )
        # Intentionally no config/retirements.json in base commit (first rollout)
        _git(repo, "add", ".")
        _git(repo, "commit", "-m", "base without debt tool or retirements")
        return _git(repo, "rev-parse", "HEAD")

    def test_same_reference_new_arch(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            base_sha = self._create_repo_with_missing_x86_source(repo)
            # Extend the same missing target to aarch64 and add retirements.json
            _write_json(
                repo / "config" / "packages" / "pkg-a" / "recipe.json",
                _minimal_recipe(
                    "pkg-a",
                    [
                        {
                            "path": "/etc/shared.conf",
                            "from": "source/config/shared.conf",
                            "mode": "0644",
                            "arches": ["x86_64", "aarch64"],
                        }
                    ],
                ),
            )
            _write_json(repo / "config" / "retirements.json", _minimal_retirements())
            _git(repo, "add", ".")
            _git(repo, "commit", "-m", "extend missing source to aarch64")

            proc = _run_cli("--root", str(repo), "--base", base_sha)
            self.assertEqual(proc.returncode, 1, proc.stderr + proc.stdout)
            self.assertIn("aarch64", proc.stdout)
            self.assertNotIn("x86_64", proc.stdout)

    def test_baseline_uses_own_tree_and_head_rules(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            base_sha = self._create_repo_with_missing_x86_source(repo)
            # Working tree fixes the missing file, base still lacks it.
            shared = repo / "config" / "shared.conf"
            shared.parent.mkdir(parents=True, exist_ok=True)
            shared.write_text("fixed\n", encoding="utf-8")
            _write_json(repo / "config" / "retirements.json", _minimal_retirements())
            _git(repo, "add", ".")
            _git(repo, "commit", "-m", "fix missing source")

            proc = _run_cli("--root", str(repo), "--base", base_sha)
            self.assertEqual(proc.returncode, 0, proc.stderr + proc.stdout)

    def test_invalid_base_sha_exits_2(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            self._create_repo_with_missing_x86_source(repo)
            _write_json(repo / "config" / "retirements.json", _minimal_retirements())
            _git(repo, "add", ".")
            proc = _run_cli("--root", str(repo), "--base", "deadbeefdeadbeef")
            self.assertEqual(proc.returncode, 2, proc.stderr)

    def test_make_check_debt_bypasses_product_config(self) -> None:
        proc = subprocess.run(
            ["make", "-s", "--no-print-directory", "check-debt"],
            cwd=ROOT,
            capture_output=True,
            text=True,
            env={**os.environ, "PROFILE": "nonexistent-profile"},
        )
        self.assertIn(proc.returncode, (0, 1), proc.stderr)
        self.assertNotIn("nonexistent-profile", proc.stderr)


if __name__ == "__main__":
    unittest.main()
