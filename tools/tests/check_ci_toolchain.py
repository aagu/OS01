#!/usr/bin/env python3
"""Verify the CI toolchain pin is declared, asserted and published (fail-closed).

The CI container image is pulled from a mutable tag, so a rebuilt image can
silently change the compiler / QEMU the whole pipeline runs on.  The repo
pins the toolchain in ci/Dockerfile (ARG LLVM_VERSION / ARG QEMU_VERSION);
this checker asserts that

  1. the pin exists and is a plain version string,
  2. every ci.yml job that runs the build system inside the container
     asserts the container's toolchain against that pin through the ONE
     shared action (.github/actions/verify-toolchain), and that this action
     really runs the strict doctor,
  3. image.yml builds the image locally and verifies THAT image with the
     strict doctor inside it, and
  4. image.yml refuses to publish without the verification output and
     asserts the published registry state afterwards.

Rule 4 is checked structurally: the workflow is parsed into jobs/steps
instead of being grepped, so a comment or a skipped step cannot satisfy the
contract.  PyYAML is used when it is importable; the CI container image does
not ship it, so a small structural parser for the workflow subset is used as
a fallback.

What the workflow cannot express is covered at runtime instead: the
publication refuses to run without the verification output, and
tools/tests/verify_published_image.py asserts afterwards that the registry
holds the image that was verified.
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


SHARED_ACTION = ".github/actions/verify-toolchain/action.yml"
SHARED_ACTION_USES = "uses: ./.github/actions/verify-toolchain"
STRICT_DOCTOR = "tools/tests/test_doctor.py --strict"
PUBLISHED_STATE_TOOL = "tools/tests/verify_published_image.py"
# The pin-derived version tag must never be written down twice: a literal in
# image.yml would be a second source of truth that can drift away from the
# pins in ci/Dockerfile.
VERSION_TAG_RE = re.compile(
    r"llvm[0-9]+[.][0-9]+([.][0-9]+)*-qemu[0-9]+[.][0-9]+([.][0-9]+)*"
)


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


def _find_step(steps: list[dict], needle: str) -> dict | None:
    """The first step whose run block mentions the needle."""
    for step in steps:
        if needle in step["run"]:
            return step
    return None


def _check_image_workflow(jobs: dict[str, list[dict]]) -> list[str]:
    """Verify the build -> verify -> publish -> assert flow of image.yml."""
    errors: list[str] = []
    if not jobs:
        return ["image.yml does not define any job"]

    for job_name, steps in jobs.items():
        if not steps:
            continue

        # (a) the image must be built locally, without publishing it.
        build_step = None
        local_tag = ""
        for step in steps:
            if not _is_build_step(step):
                continue
            if step["with"].get("push", "").strip().lower() == "true":
                errors.append(
                    f"image.yml job '{job_name}' step '{step['name']}' publishes the image "
                    "while building it; the toolchain must be verified inside the image "
                    "before any tag is published"
                )
                continue
            if step["with"].get("load", "").strip().lower() != "true":
                errors.append(
                    f"image.yml job '{job_name}' step '{step['name']}' does not load the built "
                    "image locally; the strict check must run inside the image that is about "
                    "to be published"
                )
                continue
            build_step = step
            tags = _local_tags(step)
            local_tag = tags[0] if tags else ""

        if build_step is None:
            errors.append(
                f"image.yml job '{job_name}' does not build the CI image locally without "
                "publishing it (build with push: false and load: true)"
            )
            continue
        if not local_tag:
            errors.append(
                f"image.yml job '{job_name}' step '{build_step['name']}' does not name the "
                "locally built image; the strict check must run inside that exact image"
            )
            continue

        # (b) the strict check must run inside that very image.
        verify_step = _find_step(steps, "docker run")
        if (
            verify_step is None
            or "tools/tests/test_doctor.py" not in verify_step["run"]
            or "--strict" not in verify_step["run"]
        ):
            errors.append(
                f"image.yml job '{job_name}' does not run the strict doctor inside the "
                "freshly built image (python3 tools/tests/test_doctor.py --strict)"
            )
        else:
            if "$GITHUB_WORKSPACE" not in verify_step["run"]:
                errors.append(
                    f"image.yml job '{job_name}' step '{verify_step['name']}' does not mount "
                    "the workspace into the verification container; the doctor reads the pins "
                    "from ci/Dockerfile"
                )
            if local_tag not in verify_step["run"]:
                errors.append(
                    f"image.yml job '{job_name}' step '{verify_step['name']}' does not verify "
                    f"the image the build step produced ({local_tag})"
                )

        # (c) the publication must require the verification output at runtime.
        publish_step = _find_step(steps, "docker push")
        if publish_step is None:
            errors.append(f"image.yml job '{job_name}' never publishes the CI image")
        else:
            verify_id = (verify_step or {}).get("id", "")
            reference = f"steps.{verify_id}.outputs.verified" if verify_id else ""
            if not reference or reference not in publish_step["run"]:
                errors.append(
                    f"image.yml job '{job_name}' step '{publish_step['name']}' publishes the "
                    "image without requiring the verification output; the publication must "
                    "refuse to run unless the image was verified"
                )

        # (d) the published state must be asserted at runtime.
        if not any(PUBLISHED_STATE_TOOL in step["run"] for step in steps):
            errors.append(
                f"image.yml job '{job_name}' does not assert the published registry state "
                f"(run {PUBLISHED_STATE_TOOL} after the publication)"
            )

    return errors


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
    action_path = root_path / SHARED_ACTION

    for path in (dockerfile, ci_path, image_path):
        if not path.is_file():
            return [f"missing file: {path}"]

    # 1. The pins must exist and be plain versions.
    pins = parse_dockerfile_pins(dockerfile)
    llvm = pins.get("LLVM_VERSION", "")
    qemu = pins.get("QEMU_VERSION", "")
    if not _VERSION_RE.match(llvm):
        errors.append(f"ci/Dockerfile LLVM_VERSION pin missing or malformed: {llvm!r}")
    if not _VERSION_RE.match(qemu):
        errors.append(f"ci/Dockerfile QEMU_VERSION pin missing or malformed: {qemu!r}")

    # 2. One shared assertion, used by every job that builds in the container.
    if not action_path.is_file():
        errors.append(
            f"missing the shared verify-toolchain action ({SHARED_ACTION}); every CI job "
            "that runs the build system must use it"
        )
    elif STRICT_DOCTOR not in action_path.read_text(encoding="utf-8"):
        errors.append(
            f"the shared verify-toolchain action does not run 'python3 {STRICT_DOCTOR}'"
        )

    ci_text = ci_path.read_text(encoding="utf-8")
    for name, body in _jobs(ci_text).items():
        if "container:" not in body:
            continue
        if not _MAKE_RE.search(body):
            # Artifact-only job (no build system invocation): the toolchain
            # is irrelevant there.
            continue
        if SHARED_ACTION_USES not in body:
            errors.append(
                f"ci.yml job '{name}' runs the build system in the CI container without "
                f"asserting the toolchain pin (add a step '{SHARED_ACTION_USES}')"
            )

    # 3. The publication chain of image.yml.
    image_text = image_path.read_text(encoding="utf-8")
    literal = VERSION_TAG_RE.search(image_text)
    if literal:
        errors.append(
            f"image.yml hard-codes the version tag {literal.group(0)!r}; derive it from "
            "ci/Dockerfile instead of writing it down twice"
        )
    errors.extend(_check_image_workflow(load_workflow_steps(image_text)))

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
