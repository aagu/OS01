#!/usr/bin/env python3
"""Tests for tools/tests/check_ci_toolchain.py."""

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
    "scenarios": [],
}


class CiToolchainCheckTests(unittest.TestCase):
    def _copy_minimal_repo(self, tmpdir: Path) -> Path:
        (tmpdir / ".github" / "workflows").mkdir(parents=True, exist_ok=True)
        (tmpdir / "ci").mkdir(parents=True, exist_ok=True)
        shutil.copy2(ROOT / ".github" / "workflows" / "ci.yml", tmpdir / ".github" / "workflows" / "ci.yml")
        shutil.copy2(ROOT / ".github" / "workflows" / "image.yml", tmpdir / ".github" / "workflows" / "image.yml")
        shutil.copy2(ROOT / "ci" / "Dockerfile", tmpdir / "ci" / "Dockerfile")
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

    def _move_step_before(self, text: str, step_name: str, before_name: str) -> str:
        block, rest = self._extract_step(text, step_name)
        lines = rest.splitlines(keepends=True)
        for i, line in enumerate(lines):
            if line.startswith("      - name: ") and before_name in line:
                return "".join(lines[:i]) + block + "".join(lines[i:])
        self.fail(f"step {before_name!r} not found in image.yml")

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

    def test_job_without_pin_assertion_is_reported(self):
        import check_ci_toolchain

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            ci_path = tmp_root / ".github" / "workflows" / "ci.yml"
            ci_text = ci_path.read_text(encoding="utf-8")
            self.assertIn("test_doctor.py --strict", ci_text)
            ci_path.write_text(
                ci_text.replace("python3 tools/tests/test_doctor.py --strict", "true"),
                encoding="utf-8",
            )
            errors = check_ci_toolchain.check(tmp_root)
            self.assertTrue(any("without asserting the toolchain pin" in error for error in errors))

    def test_unpublished_pin_tag_is_reported(self):
        import check_ci_toolchain

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            image_path = self._image_path(tmp_root)
            image_text = image_path.read_text(encoding="utf-8")
            pins = check_ci_toolchain.parse_dockerfile_pins(tmp_root / "ci" / "Dockerfile")
            tag = f"ghcr.io/aagu/os01-ci:llvm{pins['LLVM_VERSION']}-qemu{pins['QEMU_VERSION']}"
            self.assertIn(tag, image_text)
            image_path.write_text(
                image_text.replace(tag, ""),
                encoding="utf-8",
            )
            errors = check_ci_toolchain.check(tmp_root)
            self.assertTrue(any("pin-derived image tag" in error for error in errors))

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
            self.assertTrue(any("LLVM_VERSION pin missing" in error for error in errors))

    # -- image.yml structure: verify before publish -----------------------

    def test_missing_image_verification_is_reported(self):
        import check_ci_toolchain

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            image_path = self._image_path(tmp_root)
            image_path.write_text(
                self._remove_step(
                    image_path.read_text(encoding="utf-8"), "Verify built image toolchain"
                ),
                encoding="utf-8",
            )
            errors = check_ci_toolchain.check(tmp_root)
            self.assertTrue(
                any("inside the freshly built image" in error for error in errors), errors
            )

    def test_publish_without_verification_gate_is_reported(self):
        import check_ci_toolchain

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            image_path = self._image_path(tmp_root)
            image_path.write_text(
                self._mutate_step(
                    image_path.read_text(encoding="utf-8"),
                    "Publish verified image",
                    "if: github.event_name == 'push' && steps.verify_toolchain.outputs.verified == 'true'",
                    "if: github.event_name == 'push'",
                ),
                encoding="utf-8",
            )
            errors = check_ci_toolchain.check(tmp_root)
            self.assertTrue(
                any("without being gated on the verification step" in error for error in errors),
                errors,
            )

    def test_publish_before_verification_is_reported(self):
        import check_ci_toolchain

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            image_path = self._image_path(tmp_root)
            image_path.write_text(
                self._move_step_before(
                    image_path.read_text(encoding="utf-8"),
                    "Publish verified image",
                    "Verify built image toolchain",
                ),
                encoding="utf-8",
            )
            errors = check_ci_toolchain.check(tmp_root)
            self.assertTrue(
                any("before the strict verification" in error for error in errors), errors
            )

    def test_build_step_that_publishes_is_reported(self):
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

    # -- image.yml structure: immutable version tag + digest -------------

    def test_missing_version_tag_immutability_check_is_reported(self):
        import check_ci_toolchain

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            image_path = self._image_path(tmp_root)
            image_path.write_text(
                self._remove_step(
                    image_path.read_text(encoding="utf-8"), "Check version tag policy"
                ),
                encoding="utf-8",
            )
            errors = check_ci_toolchain.check(tmp_root)
            self.assertTrue(
                any("already exists in the registry" in error for error in errors), errors
            )

    def test_version_tag_publish_not_gated_on_immutability_check_is_reported(self):
        import check_ci_toolchain

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            image_path = self._image_path(tmp_root)
            image_path.write_text(
                self._mutate_step(
                    image_path.read_text(encoding="utf-8"),
                    "Publish verified image",
                    "steps.version_policy.outputs.",
                    "steps.policy.outputs.",
                ),
                encoding="utf-8",
            )
            errors = check_ci_toolchain.check(tmp_root)
            self.assertTrue(
                any("without gating it on the immutability check" in error for error in errors),
                errors,
            )

    def test_missing_digest_record_is_reported(self):
        import check_ci_toolchain

        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = self._copy_minimal_repo(Path(tmp))
            image_path = self._image_path(tmp_root)
            image_path.write_text(
                self._mutate_step(
                    image_path.read_text(encoding="utf-8"),
                    "Publish verified image",
                    '>> "$GITHUB_OUTPUT"',
                    '>> "$GITHUB_ENV"',
                ).replace('>> "$GITHUB_STEP_SUMMARY"', '>> "$GITHUB_ENV"'),
                encoding="utf-8",
            )
            errors = check_ci_toolchain.check(tmp_root)
            self.assertTrue(
                any("does not record the published image digest" in error for error in errors),
                errors,
            )


if __name__ == "__main__":
    unittest.main()
