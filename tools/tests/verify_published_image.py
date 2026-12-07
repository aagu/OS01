#!/usr/bin/env python3
"""Assert that the published CI image IS the image that was verified.

The publish chain is: build the image locally (never push while building),
run the strict toolchain check INSIDE that exact image, publish it, and
record its digest.  This tool is the runtime half of that contract: it
reads what the local daemon and the registry say AFTER the publication and
fails when the chain is not complete.

It is deliberately a runtime check and not a text lint.  A lint can only
say that the workflow still LOOKS like the intended flow; this tool says
what was actually published:

  * the image in the registry must be the very image that was verified
    locally (same image id, not a rebuild),
  * the per-commit tag and the :latest pointer must exist and agree,
  * the pin-derived version tag must exist, and when it was published by
    this run it must point at the image this run published.

Any doubt is a failure: a tag that cannot be read counts as missing.
"""

from __future__ import annotations

import argparse
from dataclasses import dataclass
import re
import subprocess
import sys

_DIGEST_RE = re.compile(r"^Digest:\s*(sha256:[0-9a-f]{64})\s*$", re.MULTILINE)


@dataclass(frozen=True)
class ImageFacts:
    """What the local daemon and the registry say about the publication."""

    sha_ref: str
    latest_ref: str
    version_ref: str
    verified_image: str
    verified_image_id: str | None
    published_image_id: str | None
    sha_digest: str | None
    latest_digest: str | None
    version_digest: str | None
    version_published_now: bool


def verify(facts: ImageFacts) -> list[str]:
    """Return why the publish chain is incomplete; empty means complete."""
    errors: list[str] = []

    if not facts.verified_image_id:
        errors.append(
            f"the verified image {facts.verified_image} is not available locally; "
            "its identity cannot be proven"
        )
    if not facts.published_image_id:
        errors.append(
            f"the published image {facts.sha_ref} is not available locally; "
            "it was never pushed from this runner"
        )
    if (
        facts.verified_image_id
        and facts.published_image_id
        and facts.verified_image_id != facts.published_image_id
    ):
        errors.append(
            "the published image is not the image that was verified "
            f"(verified={facts.verified_image_id}, published={facts.published_image_id})"
        )

    if not facts.sha_digest:
        errors.append(
            f"the per-commit tag {facts.sha_ref} is not published "
            "(or the registry cannot be read)"
        )
    if not facts.latest_digest:
        errors.append(
            f"the latest tag {facts.latest_ref} is not published "
            "(or the registry cannot be read)"
        )
    elif facts.sha_digest and facts.latest_digest != facts.sha_digest:
        errors.append(
            f"the latest tag points at {facts.latest_digest}, "
            f"not at the published image {facts.sha_digest}"
        )

    if not facts.version_digest:
        errors.append(
            f"the version tag {facts.version_ref} is not published "
            "(or the registry cannot be read)"
        )
    elif (
        facts.version_published_now
        and facts.sha_digest
        and facts.version_digest != facts.sha_digest
    ):
        errors.append(
            f"the version tag was published as {facts.version_digest}, "
            f"not at the published image {facts.sha_digest}"
        )

    return errors


class Docker:
    """Reads image identities and registry digests through the docker CLI."""

    def __init__(self, runner=None):
        self._runner = runner or subprocess.run

    def _run(self, argv: list[str]):
        try:
            return self._runner(
                argv,
                capture_output=True,
                text=True,
                timeout=120,
                check=False,
            )
        except (OSError, subprocess.SubprocessError) as exc:
            class _Failed:
                returncode = 1
                stdout = ""
                stderr = str(exc)

            return _Failed()

    def image_id(self, ref: str) -> str | None:
        """The local image id (config digest) of a reference, if it exists."""
        proc = self._run(
            ["docker", "image", "inspect", "--format", "{{.Id}}", ref]
        )
        if proc.returncode != 0:
            return None
        value = (proc.stdout or "").strip()
        return value or None

    def registry_digest(self, ref: str) -> str | None:
        """The manifest digest the registry serves for a reference."""
        proc = self._run(["docker", "buildx", "imagetools", "inspect", ref])
        if proc.returncode != 0:
            return None
        match = _DIGEST_RE.search(proc.stdout or "")
        return match.group(1) if match else None


def gather(
    docker,
    *,
    sha_ref: str,
    latest_ref: str,
    version_ref: str,
    verified_image: str,
    version_published_now: bool = False,
) -> ImageFacts:
    """Collect the facts of one publication from the daemon and registry."""
    return ImageFacts(
        sha_ref=sha_ref,
        latest_ref=latest_ref,
        version_ref=version_ref,
        verified_image=verified_image,
        verified_image_id=docker.image_id(verified_image),
        published_image_id=docker.image_id(sha_ref),
        sha_digest=docker.registry_digest(sha_ref),
        latest_digest=docker.registry_digest(latest_ref),
        version_digest=docker.registry_digest(version_ref),
        version_published_now=version_published_now,
    )


def main(argv: list[str] | None = None, docker=None) -> int:
    """Exit 0 when the publish chain is complete, 1 when it is not."""
    parser = argparse.ArgumentParser(
        description="Assert that the published CI image is the verified image"
    )
    parser.add_argument("--sha-ref", required=True, help="the per-commit tag")
    parser.add_argument("--latest-ref", required=True, help="the mutable pointer")
    parser.add_argument("--version-ref", required=True, help="the pin-derived tag")
    parser.add_argument(
        "--verified-image", required=True, help="the local image that was verified"
    )
    parser.add_argument(
        "--version-published-now",
        default="false",
        choices=("true", "false"),
        help="whether this run published the version tag",
    )
    args = parser.parse_args(argv)

    facts = gather(
        docker if docker is not None else Docker(),
        sha_ref=args.sha_ref,
        latest_ref=args.latest_ref,
        version_ref=args.version_ref,
        verified_image=args.verified_image,
        version_published_now=args.version_published_now == "true",
    )
    errors = verify(facts)
    for error in errors:
        print(f"verify_published_image: INCOMPLETE: {error}", file=sys.stderr)
    if errors:
        return 1
    print(
        "verify_published_image: OK (the registry holds the image that was verified)"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
