"""Verify that the x86_64 boot hands control to init as PID 1."""

# @os01-test
# id: phase-0.init-pid1
# layer: qemu_e2e
# subsystem: boot
# suite: phase-0
# scenarios: [boot.init.pid1_handoff]

COMPLETION = "init: running as PID 1"


def check_evidence(text: str) -> list[str]:
    banner, marker, _ = text.partition(COMPLETION)
    if not marker or "OS01 Init v1.0 (PID 1)" not in banner:
        return ["missing OS01 init banner preceding PID 1 startup"]
    return []
