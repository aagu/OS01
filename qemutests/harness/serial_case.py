"""Run simple serial assertions inside the existing phase-0 runner."""

import importlib
import json
import re
import time

from qemutests.harness.observe import panic_in


def load_case(root, suite, case_id):
    entries = json.loads((root / "config/test-catalog.json").read_text(encoding="utf-8"))
    for entry in entries["entries"]:
        if entry["id"] == case_id and entry.get("suite") == suite:
            source = entry["source"]
            if re.fullmatch(r"qemutests/serial_case_[a-z][a-z0-9_]*\.py", source):
                module = importlib.import_module(source[:-3].replace("/", "."))
                if (isinstance(module.COMPLETION, str) and module.COMPLETION
                        and callable(module.check_evidence)):
                    return module
    raise ValueError(f"no serial case {case_id!r} registered for {suite!r}")


def judge_serial(session, case, *, observation_s=1.0):
    """Return failure reasons for a single, monotonically bounded boot."""
    while case.COMPLETION not in session.text:
        remaining = session.deadline - time.monotonic()
        if remaining <= 0:
            return [f"timeout waiting for {case.COMPLETION!r}"]
        session.observe(min(0.25, remaining))
        if panic_in(session.text):
            return ["kernel panic before completion"]
        if session.returncode is not None:
            return ["QEMU exited before the observation window completed"]
    if session.deadline - time.monotonic() <= observation_s:
        return ["timeout: insufficient post-completion observation budget"]
    if observation_s:
        session.observe(observation_s)
    if panic_in(session.text):
        return ["kernel panic during boot or the post-completion observation window"]
    if time.monotonic() >= session.deadline:
        return ["timeout during the post-completion observation window"]
    if session.returncode is not None:
        return ["QEMU exited before the observation window completed"]
    return case.check_evidence(session.text)
