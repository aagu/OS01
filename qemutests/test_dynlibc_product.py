#!/usr/bin/env python3
"""test_dynlibc_product — T3 knob-only product image runtime acceptance
(spec 2026-11-28-dyn-libc-x86 §验收 5, review round-1 P1).

A NORMAL product image built with OS01_USER_DYNLIBC=1 (and NO
OS01_SYSTEST) must contain /lib/ld.so, /lib/libc.so and /bin/date
and must actually EXEC the dynamic program.  Manifest assertions alone
cannot prove the exec: the interpreter chain is exactly what a
SYSTEST-only gate would miss (the fixtures stay SYSTEST-only).

The scenario drives the product image with a one-shot inittab (the
INITTAB_FILE override is whitelisted across the controlled sub-make
boundary): PID 1 spawns /bin/date on the console, so the dynamic
program's own output lands on the serial stream with no interactive
shell needed.  Before booting, the runtime-only shape gate runs on the
three published artifacts.

Make invocation (this script drives make itself; run it from the repo
root):

    python3 qemutests/test_dynlibc_product.py

Exit 0 iff the shape gate passes AND the booted knob-only image prints
a plausible date line from /bin/date.
"""
TEST_MANIFEST = {
    "id": "test_dynlibc_product",
    "layer": "qemu_e2e",
    "subsystem": "libc",
    "timing": "strict",
    "tier": "nightly",
    "scenarios": ["libc.dynlibc.product_e2e"],
    "entrypoint": "test-dynlibc-product",
    "profile": "x86_64-clang",
}


import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent

# The knob-only runtime triple, relative to the artifacts dir.
RUNTIME_ARTIFACTS = ("ldso.elf", "libc.so", "date.elf")

# date(1) prints "YYYY-MM-DD HH:MM:SS" (no +FORMAT) — the year prefix
# on its own serial line is the program's own output.  +FORMAT is
# +%Y-%m: exactly YYYY-MM; MULTILINE anchors ^ to every line of the
# serial stream.
DATE_LINE_RE = re.compile(r"^[0-9]{4}-[0-9]{2}$", re.MULTILINE)

SCENARIO_INITTAB = """\
# test_dynlibc_product scenario: PID 1 runs the dynamic program once
# on the console, then restores the normal terminal respawn.  The
# inittab parser counts the ':' separators - an EMPTY id (::) adds a
# third one and is rejected as "too many fields" - so the entry uses
# a real id.
d1:once:/bin/date +%Y-%m
tty1:respawn:/bin/terminal
"""


def make(profile: str, *goals: str) -> None:
    cmd = ["make", f"PROFILE={profile}", "OS01_USER_DYNLIBC=1", *goals]
    print(f"[dynlibc-product] {' '.join(cmd)}")
    # patch(1) inside the busybox adapter drops temp files in / when
    # TMPDIR is unset (fresh-worktree recipe) — pin it for children.
    subprocess.run(cmd, cwd=REPO, check=True,
                   env={**os.environ, "TMPDIR": "/tmp"})


def shape_gate(profile: str) -> None:
    art = REPO / "build" / profile / "artifacts" / "user"
    cmd = [
        "python3", str(REPO / "tools/tests/check_interp_fixture.py"),
        "--runtime-only",
        "--ldso", str(art / "ldso.elf"),
        "--libc", str(art / "libc.so"),
        "--prog-dyn", str(art / "date.elf"),
    ]
    print(f"[dynlibc-product] {cmd[0]} ... --runtime-only")
    subprocess.run(cmd, cwd=REPO, check=True)


def parse_args() -> argparse.Namespace:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--profile", default="x86_64-clang")
    ap.add_argument("--qemu", default="qemu-system-x86_64")
    ap.add_argument("--timeout", type=float, default=90.0,
                    help="serial wait budget in seconds")
    return ap.parse_args()


def main() -> int:
    args = parse_args()

    make(args.profile, "user")
    shape_gate(args.profile)

    with tempfile.TemporaryDirectory(
            prefix="dynlibc-product-") as td:
        inittab = Path(td) / "inittab"
        # write_text: a plain fh.write would leave the bytes in the
        # Python buffer while the child make already reads the file.
        inittab.write_text(SCENARIO_INITTAB)
        inittab = str(inittab)

        # The knob derives its own IMAGE_VARIANT (mk/project.mk), so the
        # scenario image lands in image/dynlibc/ and NEVER touches the
        # normal image or the project-root disk.img compat copy (review
        # round P2: the first draft overwrote both).  Build the variant
        # image BY PATH - the `disk.img` alias would rebuild the normal
        # image as a side effect.
        image = (REPO / "build" / args.profile
                 / "image" / "dynlibc" / "disk.img")
        # The image rule registers its target under the ABSOLUTE
        # BUILD_DIR path (mk convention) - invoking the relative
        # spelling reports "no rule".
        make(args.profile, str(image), f"INITTAB_FILE={inittab}")

        if not image.exists():
            print(f"FAIL: knob image missing: {image}", file=sys.stderr)
            return 1

        sys.path.insert(0, str(REPO))
        from qemutests.harness.process import ProcessSession
        from qemutests.harness.qemu_cmd import build_qemu_x86

        argv = build_qemu_x86(
            firmware=str(REPO / "build" / args.profile / "firmware/OVMF.fd"),
            image=str(image),
            smp=1,
            serial="stdio",
            snapshot=False,
            qemu=args.qemu,
        )
        session = ProcessSession(
            argv, Path(td), args.timeout * 2, writable_stdin=True)
        session.start()
        rc = None
        hit = {}

        def date_seen(text: str) -> bool:
            # wait_for feeds text[cursor:] - the cursor only advances
            # on a match, so each candidate is the full unread suffix
            # and the date line is always contained once printed.
            m = DATE_LINE_RE.search(text)
            if m:
                hit["line"] = m.group(0)
                return True
            return False

        try:
            session.wait_for(date_seen)
        except Exception as e:  # wait_for deadline / process death
            print(f"FAIL: no date output within budget: {e}",
                  file=sys.stderr)
            print(session.text[-2000:], file=sys.stderr)
            return 1
        finally:
            rc = session.stop()
            session.close()
        # wait_for can return without a predicate match (its deadline is
        # a property, not an exception) — that is a failure, not a pass.
        if "line" not in hit:
            print("FAIL: date output not observed before budget end",
                  file=sys.stderr)
            print(session.text[-2000:], file=sys.stderr)
            return 1
        print(f"[dynlibc-product] date printed: {hit['line']!r}")
        if rc not in (0, None):
            print(f"FAIL: qemu returncode {rc}", file=sys.stderr)
            return 1

    print("PASS: dynlibc product image ran the dynamic program")
    return 0


if __name__ == "__main__":
    sys.exit(main())
