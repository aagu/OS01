#!/usr/bin/env python3
"""Tests for tools/tests/check_ci_toolchain.py.

The checker is the lint that covers what the CI engine cannot express:
the shared assertion action, the verification inside the built image, the
runtime preconditions of the publication, and the absence of a duplicated
pin literal.  Every rule below is pinned by a mutation test: the checker
must report the damage, not pass the broken repository.
"""

from __future__ import annotations

from pathlib import Path
import shutil
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
TOOLS_TESTS = ROOT / "tools" / "tests"
if str(TOOLS_TESTS) not in sys.path:
    sys.path.insert(0, str(TOOLS_TESTS))

TEST_MANIFEST = {
    "id": "test_ci_toolchain_check",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["test_framework.catalog_policy.unit"],
}

SHARED_ACTION = ".github/actions/verify-toolchain/action.yml"


class CiToolchainCheckTests(unittest.TestCase):
    def _copy_minimal_repo(self, tmpdir: Path) -> Path:
        (tmpdir / ".github" / "workflows").mkdir(parents=True, exist_ok=True)
        (tmpdir / ".github" / "actions" / "verify-toolchain").mkdir(
            parents=True, exist_ok=True
        )
        (tmpdir / "ci").mkdir(parents=True, exist_ok=True)
        shutil.copy2(ROOT / ".github" / "workflows" / "ci.yml", tmpdir / ".github" / "workflows" / "ci.yml")
        shutil.copy2(ROOT / ".github" / "workflows" / "image.yml", tmpdir / ".github" / "workflows" / "image.yml")
        shutil.copy2(ROOT / "ci" / "Dockerfile", tmpdir / "ci" / "Dockerfile")
        shutil.copy2(ROOT / SHARED_ACTION, tmpdir / SHARED_ACTION)
        return tmpdir

    # -- helpers to mutate image.yml structurally ------------------------

    def _image_path(self, root: Path) -> Path:
        return root / ".github" / "workflows" / "image.yml"

    def _remove_step(self, text: str, step_name: str) -> str:
        """Drop a whole step (its fields and the comment block below it)."""
        lines = text.splitlines(keepends=True)
        out: list[str] = []
        i = 0
        removed = False
        while i < len(lines):
            line = lines[i]
            if not removed and line.startswith("      - name: ") and step_name in line:
                removed = True
                i += 1
                while i < len(lines) and not lines[i].startswith("      - "):
                    i += 1
                continue
            out.append(line)
            i += 1
        self.assertTrue(removed, f"step {step_name!r} not found in image.yml")
        return "".join(out)

    def _extract_step(self, text: str, step_name: str) -> tuple[str, str]:
        """Split image.yml into (step block, everything else)."""
        lines = text.splitlines(keepends=True)
        start = None
        for i, line in enumerate(lines):
            if line.startswith("      - name: ") and step_name in line:
                start = i
                break
        self.assertIsNotNone(start, f"step {step_name!r} not found in image.yml")
        end = len(lines)
        for j in range(start + 1, len(lines)):
            if lines[j].startswith("      - "):
                end = j
                break
        return "".join(lines[start:end]), "".join(lines[:start] + lines[end:])

    def _mutate_step(self, text: str, step_name: str, old: str, new: str) -> str:
        block, _ = self._extract_step(text, step_name)
        self.assertIn(old, block, f"{old!r} not found in step {step_name!r}")
        self.assertEqual(text.count(block), 1, f"step {step_name!r} is not unique")
        return text.replace(block, block.replace(old, new))

    # -- the contract itself ---------------------------------------------

    def test_current_repo_is_consistent(self):
        import check_ci_toolchain

        self.assertEqual(check_ci_toolchain.check(ROOT), [])

    def test_current_repo_is_consistent_without_pyyaml(self):
        """The CI container image ships no PyYAML: the fallback parser
        must reach the same verdict as the YAML library."""
        import check_ci_toolchain

        original = check_ci_toolchain.yaml
        try:
            check_ci_toolchain.yaml = None
            self.assertEqual(check_ci_toolchain.check(ROOT), [])
        finally:
            check_ci_toolchain.yaml = original

    def test_container_job_without_the_shared_assertion_is_reported(self):
        import check_ci_toolchain

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            ci_path = tmp_root / ".github" / "workflows" / "ci.yml"
            ci_text = ci_path.read_text(encoding="utf-8")
            self.assertIn("uses: ./.github/actions/verify-toolchain", ci_text)
            ci_path.write_text(
                ci_text.replace(
                    "uses: ./.github/actions/verify-toolchain", "run: true"
                ),
                encoding="utf-8",
            )
            errors = check_ci_toolchain.check(tmp_root)
            self.assertTrue(
                any("without asserting the toolchain pin" in error for error in errors),
                errors,
            )

    def test_a_gutted_shared_action_is_reported(self):
        import check_ci_toolchain

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            action_path = tmp_root / SHARED_ACTION
            action_path.write_text(
                action_path.read_text(encoding="utf-8").replace(
                    "tools/tests/test_doctor.py --strict", "true"
                ),
                encoding="utf-8",
            )
            errors = check_ci_toolchain.check(tmp_root)
            self.assertTrue(
                any("does not run 'python3 tools/tests/test_doctor.py --strict'" in error for error in errors),
                errors,
            )

    def test_a_missing_shared_action_is_reported(self):
        import check_ci_toolchain

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            (tmp_root / SHARED_ACTION).unlink()
            errors = check_ci_toolchain.check(tmp_root)
            self.assertTrue(
                any("missing the shared verify-toolchain action" in error for error in errors),
                errors,
            )

    def test_missing_dockerfile_pin_is_reported(self):
        import check_ci_toolchain

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            dockerfile = tmp_root / "ci" / "Dockerfile"
            dockerfile.write_text(
                dockerfile.read_text(encoding="utf-8").replace("ARG LLVM_VERSION=22.1.8", ""),
                encoding="utf-8",
            )
            errors = check_ci_toolchain.check(tmp_root)
            self.assertTrue(any("LLVM_VERSION pin missing" in error for error in errors), errors)

    # -- image.yml: build, verify, publish -------------------------------

    def test_a_build_step_that_publishes_is_reported(self):
        import check_ci_toolchain

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            image_path = self._image_path(tmp_root)
            image_text = image_path.read_text(encoding="utf-8")
            self.assertIn("          push: false", image_text)
            image_path.write_text(
                image_text.replace("          push: false", "          push: true"),
                encoding="utf-8",
            )
            errors = check_ci_toolchain.check(tmp_root)
            self.assertTrue(
                any("publishes the image while building it" in error for error in errors), errors
            )

    def test_a_verification_without_the_strict_doctor_is_reported(self):
        import check_ci_toolchain

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            image_path = self._image_path(tmp_root)
            image_path.write_text(
                self._mutate_step(
                    image_path.read_text(encoding="utf-8"),
                    "Verify built image toolchain",
                    "test_doctor.py --root /work --strict",
                    "test_doctor.py --root /work",
                ),
                encoding="utf-8",
            )
            errors = check_ci_toolchain.check(tmp_root)
            self.assertTrue(
                any("does not run the strict doctor inside" in error for error in errors), errors
            )

    def test_a_verification_without_the_workspace_mount_is_reported(self):
        import check_ci_toolchain

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            image_path = self._image_path(tmp_root)
            image_path.write_text(
                self._mutate_step(
                    image_path.read_text(encoding="utf-8"),
                    "Verify built image toolchain",
                    '-v "$GITHUB_WORKSPACE:/work:ro"',
                    "-v /tmp/empty:/work:ro",
                ),
                encoding="utf-8",
            )
            errors = check_ci_toolchain.check(tmp_root)
            self.assertTrue(
                any("does not mount the workspace" in error for error in errors), errors
            )

    def test_a_publish_without_the_runtime_precondition_is_reported(self):
        import check_ci_toolchain

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            image_path = self._image_path(tmp_root)
            image_path.write_text(
                self._mutate_step(
                    image_path.read_text(encoding="utf-8"),
                    "Publish verified image",
                    'if [ "${{ steps.verify_toolchain.outputs.verified }}" != "true" ]; then',
                    "if true; then",
                ),
                encoding="utf-8",
            )
            errors = check_ci_toolchain.check(tmp_root)
            self.assertTrue(
                any("without requiring the verification output" in error for error in errors),
                errors,
            )

    def test_a_missing_published_state_assertion_is_reported(self):
        import check_ci_toolchain

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            image_path = self._image_path(tmp_root)
            image_path.write_text(
                self._remove_step(
                    image_path.read_text(encoding="utf-8"), "Assert published state"
                ),
                encoding="utf-8",
            )
            errors = check_ci_toolchain.check(tmp_root)
            self.assertTrue(
                any("does not assert the published registry state" in error for error in errors),
                errors,
            )

    def test_a_hardcoded_version_tag_is_reported(self):
        import check_ci_toolchain

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            image_path = self._image_path(tmp_root)
            image_text = image_path.read_text(encoding="utf-8")
            image_path.write_text(
                image_text.replace(
                    'repo="ghcr.io/aagu/os01-ci"',
                    'repo="ghcr.io/aagu/os01-ci"\n          # ghcr.io/aagu/os01-ci:llvm22.1.8-qemu11.1.1',
                ),
                encoding="utf-8",
            )
            errors = check_ci_toolchain.check(tmp_root)
            self.assertTrue(
                any("hard-codes the version tag" in error for error in errors), errors
            )


if __name__ == "__main__":
    unittest.main()
