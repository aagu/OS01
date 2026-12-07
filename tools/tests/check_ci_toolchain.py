#!/usr/bin/env python3
"""Verify the CI toolchain pin is declared, asserted and published (fail-closed).

The CI container image is pulled from a mutable tag, so a rebuilt image can
silently change the compiler / QEMU the whole pipeline runs on.  The repo
pins the toolchain in ci/Dockerfile (ARG LLVM_VERSION / ARG QEMU_VERSION);
this checker asserts that

  1. the pin exists and is a plain version string,
  2. every ci.yml job that runs the build system inside the container
     asserts the container's toolchain against that pin
     (tools/tests/test_doctor.py --strict) — a drifted image must fail the
     run instead of printing a warning nobody reads,
  3. image.yml publishes the pin-derived version tag, and
  4. image.yml verifies the freshly built image with that strict check
     BEFORE it publishes any tag, keeps the version tag immutable, and
     records the published digest.

Rule 4 is checked structurally: the workflow is parsed into jobs/steps
instead of being grepped, so a comment or a skipped step cannot satisfy the
contract.  PyYAML is used when it is importable; the CI container image does
not ship it, so a small structural parser for the workflow subset is used as
a fallback.

The checker is static: it reads the three files and never talks to a
container, so it can run in the harness job as a fast gate.
"""

from __future__ import annotations

import argparse
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))

from test_doctor import parse_dockerfile_pins  # noqa: E402

try:  # PyYAML is optional — the CI container image does not ship it.
    import yaml  # type: ignore
except ImportError:  # pragma: no cover - depends on the host image
    yaml = None  # type: ignore

_VERSION_RE = re.compile(r"^\d+\.\d+(\.\d+)*$")
_JOB_RE = re.compile(r"^  ([A-Za-z0-9_-]+):\s*(?:#.*)?$")
_MAKE_RE = re.compile(r"(^|[\s|;&(])make(\s|$)")

_BLOCK_MARKERS = {"|", ">", "|-", ">-", "|+", ">+"}


# ───────────────────────── workflow parsing ─────────────────────────


def _scalar(value: object) -> str:
    """Normalize a YAML scalar to the text form used by the checks."""
    if value is None:
        return ""
    if isinstance(value, bool):
        return "true" if value else "false"
    return str(value)


def _blank_step() -> dict:
    return {"name": "", "id": "", "uses": "", "run": "", "if": "", "with": {}}


def _strip_comment(value: str) -> str:
    """Drop a trailing YAML comment from a plain scalar."""
    idx = value.find(" #")
    if idx != -1:
        return value[:idx].strip()
    return value.strip()


def _collect_block(lines: list[str], start: int, parent_indent: int) -> tuple[str, int]:
    """Collect a block scalar body (| / >) that is indented past its key."""
    out: list[str] = []
    i = start
    while i < len(lines):
        raw = lines[i].rstrip()
        if not raw.strip():
            out.append("")
            i += 1
            continue
        indent = len(raw) - len(raw.lstrip(" "))
        if indent <= parent_indent:
            break
        out.append(raw.strip())
        i += 1
    while out and not out[-1]:
        out.pop()
    return "\n".join(out), i


def _collect_mapping(lines: list[str], start: int, indent: int) -> tuple[dict[str, str], int]:
    """Collect a nested mapping (a step's `with:` block)."""
    mapping: dict[str, str] = {}
    key_re = re.compile(r"^ {" + str(indent) + r"}([A-Za-z0-9_.\-]+):\s*(.*)$")
    i = start
    while i < len(lines):
        raw = lines[i].rstrip()
        if not raw.strip() or raw.strip().startswith("#"):
            i += 1
            continue
        if len(raw) - len(raw.lstrip(" ")) != indent:
            break
        m = key_re.match(raw)
        if not m:
            break
        key = m.group(1)
        value = m.group(2)
        if value.strip() in _BLOCK_MARKERS:
            block, i = _collect_block(lines, i + 1, indent)
            mapping[key] = block
            continue
        mapping[key] = _strip_comment(value)
        i += 1
    return mapping, i


def _parse_steps(lines: list[str], start: int) -> tuple[list[dict], int]:
    """Parse the `steps:` list of one job (fallback parser)."""
    steps: list[dict] = []
    step_re = re.compile(r"^ {6}- ?(.*)$")
    field_re = re.compile(r"^ {8}([A-Za-z0-9_.\-]+):\s*(.*)$")
    cur: dict | None = None
    i = start
    while i < len(lines):
        raw = lines[i].rstrip()
        stripped = raw.strip()
        if not stripped or stripped.startswith("#"):
            i += 1
            continue
        indent = len(raw) - len(raw.lstrip(" "))
        if indent < 6:
            break
        m = step_re.match(raw)
        if m and indent == 6:
            cur = _blank_step()
            steps.append(cur)
            rest = m.group(1).strip()
            if rest:
                key, _, value = rest.partition(":")
                if key.strip() == "with":
                    cur["with"], i = _collect_mapping(lines, i + 1, 10)
                    continue
                cur[key.strip()] = _strip_comment(value)
            i += 1
            continue
        if cur is None:
            i += 1
            continue
        m = field_re.match(raw)
        if m and indent == 8:
            key = m.group(1)
            value = m.group(2)
            if value.strip() in _BLOCK_MARKERS:
                block, i = _collect_block(lines, i + 1, 8)
                cur[key] = block
                continue
            if key == "with":
                cur["with"], i = _collect_mapping(lines, i + 1, 10)
                continue
            cur[key] = _strip_comment(value)
            i += 1
            continue
        i += 1
    return steps, i


def _parse_jobs_fallback(text: str) -> dict[str, list[dict]]:
    """Parse {job: [step, ...]} without a YAML library (fallback parser)."""
    lines = text.splitlines()
    jobs: dict[str, list[dict]] = {}
    job: str | None = None
    in_jobs = False
    i = 0
    while i < len(lines):
        raw = lines[i].rstrip()
        stripped = raw.strip()
        if not stripped or stripped.startswith("#"):
            i += 1
            continue
        indent = len(raw) - len(raw.lstrip(" "))
        if indent == 0:
            in_jobs = stripped.split(":")[0].strip() == "jobs"
            job = None
            i += 1
            continue
        if not in_jobs:
            i += 1
            continue
        m = _JOB_RE.match(raw)
        if m and indent == 2:
            job = m.group(1)
            jobs.setdefault(job, [])
            i += 1
            continue
        if job is None:
            i += 1
            continue
        if indent == 4 and stripped.split(":")[0].strip() == "steps":
            steps, i = _parse_steps(lines, i + 1)
            jobs[job] = steps
            continue
        i += 1
    return jobs


def load_workflow_steps(text: str) -> dict[str, list[dict]]:
    """Return {job_name: [step, ...]} for a GitHub Actions workflow."""
    if yaml is not None:
        doc = yaml.safe_load(text) or {}
        jobs = doc.get("jobs") if isinstance(doc, dict) else None
        out: dict[str, list[dict]] = {}
        for name, job in (jobs or {}).items():
            steps: list[dict] = []
            for raw_step in (job or {}).get("steps") or []:
                step = _blank_step()
                step["name"] = _scalar(raw_step.get("name"))
                step["id"] = _scalar(raw_step.get("id"))
                step["uses"] = _scalar(raw_step.get("uses"))
                step["run"] = _scalar(raw_step.get("run"))
                step["if"] = _scalar(raw_step.get("if"))
                step["with"] = {
                    str(k): _scalar(v) for k, v in (raw_step.get("with") or {}).items()
                }
                steps.append(step)
            out[str(name)] = steps
        return out
    return _parse_jobs_fallback(text)


# ───────────────────────── step classification ─────────────────────────


def _is_build_step(step: dict) -> bool:
    if "docker/build" in step["uses"]:
        return True
    return "docker build " in step["run"] or "docker buildx build" in step["run"]


def _is_publish_step(step: dict) -> bool:
    if "docker/build-push-action" in step["uses"]:
        return step["with"].get("push", "").strip().lower() == "true"
    return "docker push " in step["run"]


def _is_registry_inspect(text: str) -> bool:
    return (
        "imagetools inspect" in text
        or "manifest inspect" in text
        or "RepoDigests" in text
    )


def _local_tags(step: dict) -> list[str]:
    tags = [t.strip() for t in step["with"].get("tags", "").splitlines() if t.strip()]
    if tags:
        return tags
    m = re.search(r"-t\s+(\S+)", step["run"])
    return [m.group(1)] if m else []


def _is_strict_verify_step(step: dict, local_tags: list[str]) -> bool:
    """True for a step that runs the strict doctor inside the built image."""
    run = step["run"]
    if "docker run" not in run:
        return False
    if "tools/tests/test_doctor.py" not in run or "--strict" not in run:
        return False
    if not any(tag in run for tag in local_tags):
        return False
    # The doctor reads the pins from ci/Dockerfile, so the checkout has to
    # be reachable inside the container.
    if "-v " not in run:
        return False
    return "GITHUB_WORKSPACE" in run or "github.workspace" in run


def _step_text(step: dict) -> str:
    return step["run"] + "\n" + "\n".join(step["with"].values())


# ───────────────────────── image.yml contract ─────────────────────────


def _check_image_workflow(jobs: dict[str, list[dict]], expected_tag: str | None) -> list[str]:
    """Structurally verify the build → verify → publish flow of image.yml."""
    errors: list[str] = []
    if not jobs:
        return ["image.yml does not define any job"]

    for job_name, steps in jobs.items():
        if not steps:
            continue

        # (a) the image must be built locally, without publishing it.
        build_index = -1
        local_tags: list[str] = []
        for index, step in enumerate(steps):
            if not _is_build_step(step):
                continue
            push = step["with"].get("push", "").strip().lower()
            loads_locally = (
                step["with"].get("load", "").strip().lower() == "true"
                or "docker load" in step["run"]
                or "docker save" in step["run"]
            )
            if push == "true":
                errors.append(
                    f"image.yml job '{job_name}' step '{step['name']}' publishes the image "
                    "while building it; the toolchain must be verified inside the image "
                    "before any tag is published"
                )
                continue
            if not loads_locally:
                errors.append(
                    f"image.yml job '{job_name}' step '{step['name']}' does not load the built "
                    "image locally; the strict check must run inside the image that is about "
                    "to be published"
                )
                continue
            build_index = index
            local_tags = _local_tags(step)

        if build_index < 0:
            errors.append(
                f"image.yml job '{job_name}' does not build the CI image locally without "
                "publishing it (build with push: false and load: true)"
            )
            continue
        if not local_tags:
            errors.append(
                f"image.yml job '{job_name}' does not name the locally built image; the "
                "strict check must run inside that exact image"
            )
            continue

        # (b) the strict check must run inside the freshly built image,
        #     after the build and before any publication.
        verify_index = -1
        verify_step: dict | None = None
        for index in range(build_index + 1, len(steps)):
            if _is_strict_verify_step(steps[index], local_tags):
                verify_index = index
                verify_step = steps[index]
                break
        if verify_step is None:
            errors.append(
                f"image.yml job '{job_name}' does not run "
                "'python3 tools/tests/test_doctor.py --strict' inside the freshly built image "
                f"({', '.join(local_tags)}) before publishing it"
            )
            continue
        verify_cond = verify_step["if"].strip()
        if verify_cond and "success()" not in verify_cond:
            errors.append(
                f"image.yml job '{job_name}' step '{verify_step['name']}' can be skipped "
                f"(if: {verify_cond}); the verification of the image to publish must always run"
            )
        if not verify_step["id"]:
            errors.append(
                f"image.yml job '{job_name}' step '{verify_step['name']}' has no step id; "
                "the publication cannot be gated on its result"
            )

        # (c) every publication must come after the verification and be
        #     conditioned on it.
        publish_steps = [(i, s) for i, s in enumerate(steps) if _is_publish_step(s)]
        if not publish_steps:
            errors.append(f"image.yml job '{job_name}' never publishes the CI image")
        for index, step in publish_steps:
            if index <= verify_index:
                errors.append(
                    f"image.yml job '{job_name}' step '{step['name']}' publishes the image "
                    "before the strict verification of the built image"
                )
            cond = step["if"].strip()
            gated = "success()" in cond or (
                verify_step["id"] and f"steps.{verify_step['id']}." in cond
            )
            if not cond:
                errors.append(
                    f"image.yml job '{job_name}' step '{step['name']}' publishes the image "
                    "without any condition; it must be gated on the verification step"
                )
            elif not gated:
                errors.append(
                    f"image.yml job '{job_name}' step '{step['name']}' publishes the image "
                    f"without being gated on the verification step '{verify_step['name']}'"
                )

        # (d) the digest of the published image must be recorded.
        if not any(
            ("$GITHUB_OUTPUT" in step["run"] or "$GITHUB_STEP_SUMMARY" in step["run"])
            and "digest" in step["run"]
            and _is_registry_inspect(step["run"])
            for _, step in publish_steps
        ):
            errors.append(
                f"image.yml job '{job_name}' does not record the published image digest; "
                "the digest identifies the image that has to be reproduced"
            )

        if expected_tag is None:
            continue

        # (e) the pin-derived tag must be published by a publish step.
        if not any(expected_tag in _step_text(step) for _, step in publish_steps):
            errors.append(
                f"image.yml does not publish the pin-derived image tag {expected_tag!r} "
                "(the pinned toolchain must stay addressable)"
            )

        # (f) the version tag must be immutable: the registry is queried
        #     before it is published, and the publication is gated on that
        #     query.
        policy_index = -1
        policy_step: dict | None = None
        for index, step in enumerate(steps):
            if (
                expected_tag in step["run"]
                and _is_registry_inspect(step["run"])
                and not _is_publish_step(step)
            ):
                policy_index = index
                policy_step = step
                break
        if policy_step is None:
            errors.append(
                "image.yml does not check whether the pin-derived tag already exists in the "
                "registry; the version tag must be published at most once and never "
                "overwritten"
            )
            continue
        if not policy_step["id"]:
            errors.append(
                f"image.yml job '{job_name}' step '{policy_step['name']}' has no step id; "
                "the version tag publication cannot be gated on the immutability check"
            )
        for index, step in publish_steps:
            if expected_tag not in _step_text(step):
                continue
            if policy_index > index:
                errors.append(
                    f"image.yml job '{job_name}' step '{step['name']}' publishes the version "
                    "tag before the registry was queried for it"
                )
            policy_ref = f"steps.{policy_step['id']}.outputs."
            if policy_ref not in step["run"]:
                errors.append(
                    f"image.yml job '{job_name}' step '{step['name']}' publishes the version "
                    "tag without gating it on the immutability check; an existing version "
                    "tag must never be overwritten"
                )
            elif step["run"].find(policy_ref) > step["run"].find(expected_tag):
                errors.append(
                    f"image.yml job '{job_name}' step '{step['name']}' pushes the version tag "
                    "before it consults the immutability check"
                )

    return errors


# ─────────────────────────────── check ───────────────────────────────


def _jobs(ci_text: str) -> dict[str, str]:
    """Split a workflow file into {job_name: body} for the top-level jobs."""
    jobs: dict[str, list[str]] = {}
    current: str | None = None
    in_jobs = False

    for line in ci_text.splitlines():
        if re.match(r"^jobs:\s*$", line):
            in_jobs = True
            continue
        if not in_jobs:
            continue
        m = _JOB_RE.match(line)
        if m:
            current = m.group(1)
            jobs[current] = []
            continue
        if current is None:
            continue
        if not line.strip():
            jobs[current].append("")
            continue
        if line[0].isspace():
            jobs[current].append(line)
        else:
            current = None

    return {name: "\n".join(body) for name, body in jobs.items()}


def check(root: str | Path = ".") -> list[str]:
    """Return a list of drift/contract errors; empty list means consistent."""
    root_path = Path(root).resolve()
    errors: list[str] = []

    dockerfile = root_path / "ci" / "Dockerfile"
    ci_path = root_path / ".github" / "workflows" / "ci.yml"
    image_path = root_path / ".github" / "workflows" / "image.yml"

    for path in (dockerfile, ci_path, image_path):
        if not path.is_file():
            return [f"missing file: {path}"]

    pins = parse_dockerfile_pins(dockerfile)
    llvm = pins.get("LLVM_VERSION", "")
    qemu = pins.get("QEMU_VERSION", "")
    if not _VERSION_RE.match(llvm):
        errors.append(f"ci/Dockerfile LLVM_VERSION pin missing or malformed: {llvm!r}")
    if not _VERSION_RE.match(qemu):
        errors.append(f"ci/Dockerfile QEMU_VERSION pin missing or malformed: {qemu!r}")

    # 2. Every container job that runs the build system must assert the pin.
    ci_text = ci_path.read_text(encoding="utf-8")
    for name, body in _jobs(ci_text).items():
        if "container:" not in body:
            continue
        if not _MAKE_RE.search(body):
            # Artifact-only job (no build system invocation): the toolchain
            # is irrelevant there.
            continue
        if "test_doctor.py --strict" not in body:
            errors.append(
                f"ci.yml job '{name}' runs the build system in the CI container "
                "without asserting the toolchain pin (add a 'Verify toolchain' "
                "step running 'python3 tools/tests/test_doctor.py --strict')"
            )

    # 3. + 4. image.yml must publish the pin-derived tag, and it must only
    #        publish an image that was verified before.
    expected_tag: str | None = None
    if _VERSION_RE.match(llvm) and _VERSION_RE.match(qemu):
        expected_tag = f"ghcr.io/aagu/os01-ci:llvm{llvm}-qemu{qemu}"
    image_text = image_path.read_text(encoding="utf-8")
    errors.extend(_check_image_workflow(load_workflow_steps(image_text), expected_tag))

    return errors


def main(root: str | Path = ".") -> int:
    errors = check(root)
    if errors:
        for err in errors:
            print(f"check_ci_toolchain: DRIFT: {err}", file=sys.stderr)
        return 1
    print("check_ci_toolchain: OK (CI toolchain pin is declared, asserted and published)")
    return 0


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Check the CI toolchain pin contract")
    parser.add_argument("--root", default=".", help="Repository root directory")
    args = parser.parse_args()
    sys.exit(main(args.root))
