#!/usr/bin/env python3
"""Tests for tools/tests/verify_published_image.py."""

from __future__ import annotations

from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
TOOLS_TESTS = ROOT / "tools" / "tests"
if str(TOOLS_TESTS) not in sys.path:
    sys.path.insert(0, str(TOOLS_TESTS))

TEST_MANIFEST = {
    "id": "test_verify_published_image",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": ["test_framework.build_contract.unit"],
}


def _facts(**overrides):
    """A complete publish chain; individual tests break exactly one fact."""
    import verify_published_image as vpi

    base = {
        "sha_ref": "ghcr.io/aagu/os01-ci:abc123",
        "latest_ref": "ghcr.io/aagu/os01-ci:latest",
        "version_ref": "ghcr.io/aagu/os01-ci:llvm22.1.8-qemu11.1.1",
        "verified_image": "os01-ci:verify",
        "verified_image_id": "sha256:aaaa",
        "published_image_id": "sha256:aaaa",
        "sha_digest": "sha256:1111",
        "latest_digest": "sha256:1111",
        "version_digest": "sha256:1111",
        "version_published_now": True,
    }
    base.update(overrides)
    return vpi.ImageFacts(**base)


class _FakeDocker:
    """A Docker stand-in that answers from a table."""

    def __init__(self, image_ids=None, digests=None):
        self.image_ids = dict(image_ids or {})
        self.digests = dict(digests or {})
        self.calls: list[tuple[str, str]] = []

    def image_id(self, ref: str) -> str | None:
        self.calls.append(("image_id", ref))
        return self.image_ids.get(ref)

    def registry_digest(self, ref: str) -> str | None:
        self.calls.append(("registry_digest", ref))
        return self.digests.get(ref)


class PublishChainTests(unittest.TestCase):
    """The pure verdict: which facts make the publish chain incomplete."""

    def test_a_complete_chain_reports_nothing(self) -> None:
        import verify_published_image as vpi

        self.assertEqual(vpi.verify(_facts()), [])

    def test_the_verified_image_must_still_exist_locally(self) -> None:
        import verify_published_image as vpi

        errors = vpi.verify(_facts(verified_image_id=None))
        self.assertTrue(any("verified image" in error for error in errors), errors)

    def test_the_published_image_must_exist_locally(self) -> None:
        import verify_published_image as vpi

        errors = vpi.verify(_facts(published_image_id=None))
        self.assertTrue(any("published image" in error for error in errors), errors)

    def test_the_published_image_must_be_the_verified_one(self) -> None:
        import verify_published_image as vpi

        errors = vpi.verify(_facts(published_image_id="sha256:bbbb"))
        self.assertTrue(
            any("is not the image that was verified" in error for error in errors), errors
        )

    def test_the_per_commit_tag_must_be_published(self) -> None:
        import verify_published_image as vpi

        errors = vpi.verify(_facts(sha_digest=None))
        self.assertTrue(any("per-commit tag" in error for error in errors), errors)

    def test_the_latest_tag_must_be_published(self) -> None:
        import verify_published_image as vpi

        errors = vpi.verify(_facts(latest_digest=None))
        self.assertTrue(any("latest tag" in error for error in errors), errors)

    def test_the_latest_tag_must_point_at_the_published_image(self) -> None:
        import verify_published_image as vpi

        errors = vpi.verify(_facts(latest_digest="sha256:2222"))
        self.assertTrue(
            any("latest tag points at" in error for error in errors), errors
        )

    def test_the_version_tag_must_be_published(self) -> None:
        import verify_published_image as vpi

        errors = vpi.verify(_facts(version_digest=None))
        self.assertTrue(any("version tag" in error for error in errors), errors)

    def test_a_version_tag_published_now_must_match_the_published_image(self) -> None:
        import verify_published_image as vpi

        errors = vpi.verify(
            _facts(version_digest="sha256:3333", version_published_now=True)
        )
        self.assertTrue(
            any("version tag was published as" in error for error in errors), errors
        )

    def test_an_older_version_tag_may_point_at_an_earlier_verified_build(self) -> None:
        """An immutable version tag keeps the FIRST verified image of a pin
        set; a later build must not be expected to match it."""
        import verify_published_image as vpi

        errors = vpi.verify(
            _facts(version_digest="sha256:3333", version_published_now=False)
        )
        self.assertEqual(errors, [])


class GatherTests(unittest.TestCase):
    """The facts are read from the local daemon and from the registry."""

    def test_gather_reads_both_ends_of_the_chain(self) -> None:
        import verify_published_image as vpi

        docker = _FakeDocker(
            image_ids={
                "os01-ci:verify": "sha256:aaaa",
                "ghcr.io/aagu/os01-ci:abc123": "sha256:aaaa",
            },
            digests={
                "ghcr.io/aagu/os01-ci:abc123": "sha256:1111",
                "ghcr.io/aagu/os01-ci:latest": "sha256:1111",
                "ghcr.io/aagu/os01-ci:llvm22.1.8-qemu11.1.1": "sha256:1111",
            },
        )
        facts = vpi.gather(
            docker,
            sha_ref="ghcr.io/aagu/os01-ci:abc123",
            latest_ref="ghcr.io/aagu/os01-ci:latest",
            version_ref="ghcr.io/aagu/os01-ci:llvm22.1.8-qemu11.1.1",
            verified_image="os01-ci:verify",
            version_published_now=True,
        )
        self.assertEqual(vpi.verify(facts), [])
        self.assertEqual(facts.verified_image_id, "sha256:aaaa")
        self.assertEqual(facts.sha_digest, "sha256:1111")
        self.assertIn(
            ("registry_digest", "ghcr.io/aagu/os01-ci:latest"), docker.calls
        )

    def test_a_missing_registry_entry_is_reported_as_a_missing_digest(self) -> None:
        import verify_published_image as vpi

        docker = _FakeDocker(
            image_ids={
                "os01-ci:verify": "sha256:aaaa",
                "ghcr.io/aagu/os01-ci:abc123": "sha256:aaaa",
            },
            digests={"ghcr.io/aagu/os01-ci:abc123": "sha256:1111"},
        )
        facts = vpi.gather(
            docker,
            sha_ref="ghcr.io/aagu/os01-ci:abc123",
            latest_ref="ghcr.io/aagu/os01-ci:latest",
            version_ref="ghcr.io/aagu/os01-ci:llvm22.1.8-qemu11.1.1",
            verified_image="os01-ci:verify",
            version_published_now=False,
        )
        self.assertIsNone(facts.latest_digest)
        self.assertTrue(vpi.verify(facts))


class CliTests(unittest.TestCase):
    """The tool is a gate: it must fail the job when the chain is broken."""

    def test_the_cli_exits_zero_on_a_complete_chain(self) -> None:
        import verify_published_image as vpi

        code = vpi.main(
            [
                "--sha-ref",
                "ghcr.io/aagu/os01-ci:abc123",
                "--latest-ref",
                "ghcr.io/aagu/os01-ci:latest",
                "--version-ref",
                "ghcr.io/aagu/os01-ci:llvm22.1.8-qemu11.1.1",
                "--verified-image",
                "os01-ci:verify",
            ],
            docker=_FakeDocker(
                image_ids={
                    "os01-ci:verify": "sha256:aaaa",
                    "ghcr.io/aagu/os01-ci:abc123": "sha256:aaaa",
                },
                digests={
                    "ghcr.io/aagu/os01-ci:abc123": "sha256:1111",
                    "ghcr.io/aagu/os01-ci:latest": "sha256:1111",
                    "ghcr.io/aagu/os01-ci:llvm22.1.8-qemu11.1.1": "sha256:1111",
                },
            ),
        )
        self.assertEqual(code, 0)

    def test_the_cli_exits_non_zero_on_a_broken_chain(self) -> None:
        import verify_published_image as vpi

        code = vpi.main(
            [
                "--sha-ref",
                "ghcr.io/aagu/os01-ci:abc123",
                "--latest-ref",
                "ghcr.io/aagu/os01-ci:latest",
                "--version-ref",
                "ghcr.io/aagu/os01-ci:llvm22.1.8-qemu11.1.1",
                "--verified-image",
                "os01-ci:verify",
            ],
            docker=_FakeDocker(
                image_ids={
                    "os01-ci:verify": "sha256:aaaa",
                    "ghcr.io/aagu/os01-ci:abc123": "sha256:bbbb",
                },
                digests={
                    "ghcr.io/aagu/os01-ci:abc123": "sha256:1111",
                    "ghcr.io/aagu/os01-ci:latest": "sha256:2222",
                    "ghcr.io/aagu/os01-ci:llvm22.1.8-qemu11.1.1": "sha256:1111",
                },
            ),
        )
        self.assertEqual(code, 1)


if __name__ == "__main__":
    unittest.main()
