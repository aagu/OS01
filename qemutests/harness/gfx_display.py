"""Shared helpers for retained GUI display QEMU suites (wm/terminal/desktop/gfx)."""

from __future__ import annotations

import hashlib
import operator
from pathlib import Path
from typing import List, Optional

from qemutests.harness.ppm import Surface


def is_fault_pure_color(surface: Surface) -> bool:
    """Check if the surface displays the legacy fault-tool magenta (255, 0, 170)."""
    samples = [
        (surface.width // 2, surface.height // 2),
        (surface.width // 4, surface.height // 4),
        (3 * surface.width // 4, 3 * surface.height // 4),
    ]
    for x, y in samples:
        r, g, b = surface.pixel(x, y)
        if not (r >= 200 and g <= 50 and b >= 120):
            return False
    return True


def surface_diff(s1: Surface, s2: Surface) -> float:
    if s1.width != s2.width or s1.height != s2.height:
        return 1.0
    n = s1.width * s1.height
    if n == 0:
        return 0.0
    pa = s1.pixels
    pb = s2.pixels
    limit = min(len(pa), len(pb))
    if limit == len(pa) == len(pb) and pa == pb:
        return 0.0
    step = 3 * 4096
    diff = 0
    for off in range(0, limit, step):
        ca = pa[off:min(off + step, limit)]
        cb = pb[off:min(off + step, limit)]
        if ca == cb:
            continue
        k = len(ca) // 3
        if k and ca[:3] != cb[:3] and ca == ca[:3] * k and cb == cb[:3] * k:
            diff += k
            continue
        diff += sum(map(operator.ne,
                        zip(ca[0::3], ca[1::3], ca[2::3]),
                        zip(cb[0::3], cb[1::3], cb[2::3])))
    return diff / n


def sha256_file(path: Path) -> Optional[str]:
    if not path.is_file():
        return None
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while chunk := f.read(65536):
            h.update(chunk)
    return h.hexdigest()


def x86_gui_qemu_argv(image: str, firmware: str, qmp_sock: str, smp: int = 1) -> List[str]:
    """QEMU argv for the retained x86_64 GUI QMP/screendump suites."""
    return [
        "qemu-system-x86_64",
        "-accel", "tcg",
        "-M", "q35",
        "-m", "512",
        "-smp", str(smp),
        "-drive", f"if=pflash,format=raw,readonly=on,file={firmware}",
        "-drive", f"file={image},format=raw,if=none,id=disk",
        "-device", "ahci,id=ahci",
        "-device", "ide-hd,drive=disk,bus=ahci.0",
        "-object", "rng-random,filename=/dev/urandom,id=rng0",
        "-device", "virtio-rng-pci,rng=rng0",
        "-snapshot",
        "-display", "none",
        "-serial", "stdio",
        "-no-reboot",
        "-qmp", f"unix:{qmp_sock},server,nowait",
    ]
