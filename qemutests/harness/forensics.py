"""qemutests/harness/forensics.py — Automatic failure forensics bundle capture."""
from __future__ import annotations

import json
import time
from pathlib import Path
from typing import Any


def capture_forensics(
    qmp: Any,
    run_dir: str | Path,
    *,
    arch: str,
    reason: str,
    kernel_elf: str | Path | None = None,
    has_display: bool = False,
    timeout: float = 5.0,
    panic_event: dict[str, Any] | None = None,
) -> dict[str, Any]:
    """Capture QMP status, registers, optional screendump, and events into forensics.json."""
    out_dir = Path(run_dir)
    out_dir.mkdir(parents=True, exist_ok=True)

    bundle: dict[str, Any] = {
        "schema_version": 1,
        "timestamp": time.time(),
        "arch": arch,
        "reason": reason,
        "kernel_elf": str(kernel_elf) if kernel_elf is not None else None,
        "panic_event": panic_event,
        "status": None,
        "registers": None,
        "screendump": None,
        "events": [],
        "errors": [],
    }

    if qmp is not None:
        try:
            bundle["status"] = qmp.query_status()
        except Exception as exc:
            bundle["errors"].append(f"query_status: {exc}")

        try:
            bundle["registers"] = qmp.info_registers()
        except Exception as exc:
            bundle["errors"].append(f"info_registers: {exc}")

        if has_display:
            shot = out_dir / "forensics_screen.ppm"
            try:
                qmp.screendump(shot)
                bundle["screendump"] = str(shot)
            except Exception as exc:
                bundle["errors"].append(f"screendump: {exc}")

        try:
            bundle["events"] = list(getattr(qmp, "events", []))
            extra = qmp.poll_events(timeout=min(0.1, timeout))
            if extra:
                bundle["events"].extend(extra)
        except Exception as exc:
            bundle["errors"].append(f"poll_events: {exc}")

    out_path = out_dir / "forensics.json"
    out_path.write_text(json.dumps(bundle, indent=2) + "\n", encoding="utf-8")
    return bundle
