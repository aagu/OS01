#!/usr/bin/env python3
"""qemutests/fb_pixel_verify.py — host-visible framebuffer pixel acceptance.

Boots the OS01 guest with the framebuffer pixel-acceptance program as the
only display owner, waits for its DONE markers on the serial log and
compares a QMP screendump of the settled frame against the pixel pattern
recomputed HERE (independently of the guest program).

What it proves:
  * the full present put the expected pixels on the screen (every pixel is
    compared, not a checksum);
  * the rect present changed exactly the requested rectangle and nothing
    else.

What it does NOT prove:
  * that the display never showed a half-updated frame while the guest was
    still writing (a screendump of a settled frame says nothing about the
    sampling history).

Usage:
  qemutests/fb_pixel_verify.py --disk <disk.img> [--accel kvm|tcg]
                               [--out <dir>] [--timeout 180]
"""

import argparse
import json
import os
import sys
import time
from pathlib import Path

_ROOT = Path(__file__).resolve().parents[1]
if str(_ROOT) not in sys.path:
    sys.path.insert(0, str(_ROOT))

from qemutests.harness.machine import MachineProfile, MachineSession  # noqa: E402
from qemutests.harness.ppm import read_ppm  # noqa: E402
from qemutests.harness.qmp import QmpError  # noqa: E402
from qemutests.boot_suite import write_suite_report  # noqa: E402
from qemutests.harness.result import RunArchive  # noqa: E402

SUITE = "fb-pixel-verify"

# ── The pixel contract (must match user/fb_pixel_test/fb_pixel_test.c) ──
FRAME_OLD = 1
FRAME_FULL = 2
FRAME_RECT = 3
FRAME_BATCH = 4
RECT_X, RECT_Y, RECT_W, RECT_H = 17, 23, 127, 61
BAT_X0, BAT_Y0, BAT_W0, BAT_H0 = 200, 100, 40, 30
BAT_X1, BAT_Y1, BAT_W1, BAT_H1 = 300, 240, 25, 25


def pattern_pixel(frame, x, y):
    chk = ((x >> 4) ^ (y >> 4)) & 1
    r = (x * 7 + frame * 13 + chk * 97) & 0xFF
    g = (y * 11 + frame * 29 + chk * 53) & 0xFF
    b = ((x ^ y) * 3 + frame * 41) & 0xFF
    return (r, g, b)


def expected_full(x, y):
    return pattern_pixel(FRAME_FULL, x, y)


def expected_after_rect(x, y):
    if RECT_X <= x < RECT_X + RECT_W and RECT_Y <= y < RECT_Y + RECT_H:
        return pattern_pixel(FRAME_RECT, x, y)
    return pattern_pixel(FRAME_FULL, x, y)


def expected_after_batch(x, y):
    """Two disjoint rects carry seed FRAME_BATCH.  The rect step's own
    rectangle keeps seed FRAME_RECT (the batch present does not touch
    it), and everywhere else keeps the FULL-frame background."""
    if (BAT_X0 <= x < BAT_X0 + BAT_W0 and BAT_Y0 <= y < BAT_Y0 + BAT_H0) or \
       (BAT_X1 <= x < BAT_X1 + BAT_W1 and BAT_Y1 <= y < BAT_Y1 + BAT_H1):
        return pattern_pixel(FRAME_BATCH, x, y)
    if RECT_X <= x < RECT_X + RECT_W and RECT_Y <= y < RECT_Y + RECT_H:
        return pattern_pixel(FRAME_RECT, x, y)
    return pattern_pixel(FRAME_FULL, x, y)


def dump_and_compare(qmp, outdir, tag, stamp, expected_fn, tries=12, delay=0.5):
    """Take screendumps until the picture matches, but at most `tries`
    times.  QEMU refreshes the display surface periodically, so the first
    dump after a present can still show the previous content; the retry
    is BOUNDED and the delay is reported, so a permanently wrong picture
    is never hidden by an endless retry."""
    attempts = []
    first_ppm = None
    w = h = 0
    body = b""
    res = None
    ppm = None
    for i in range(tries):
        # Every attempt gets its OWN file: with a shared name the later
        # attempts would overwrite the first one and "first_ppm" would
        # point at a different picture than the one it was taken from.
        ppm = os.path.join(outdir, "%s-%s-attempt%d.ppm" % (tag, stamp, i))
        try:
            qmp.execute("screendump", {"filename": ppm, "format": "ppm"})
        except QmpError as exc:
            return {"error": f"screendump failed: {exc}", "attempts": attempts}
        if first_ppm is None:
            first_ppm = ppm
        w, h, body = read_ppm(ppm)
        res = compare(w, h, body, expected_fn)
        res["attempt"] = i
        res["ppm"] = ppm
        attempts.append({"attempt": i, "ppm": ppm, "width": w, "height": h,
                         "pixels": res["pixels"], "mismatches": res["mismatches"],
                         "kind": res["kind"]})
        if res["mismatches"] == 0:
            res["first_ppm"] = first_ppm
            res["tries_used"] = i + 1
            res["attempts"] = attempts
            return res
        time.sleep(delay)
    res["attempt"] = tries - 1
    res["ppm"] = ppm
    res["first_ppm"] = first_ppm
    res["tries_used"] = tries
    res["attempts"] = attempts
    return res


_FRAME_CACHE: dict[tuple[int, int, object], bytes] = {}


def _expected_bytes(w: int, h: int, expected_fn) -> bytes:
    key = (w, h, expected_fn)
    buf = _FRAME_CACHE.get(key)
    if buf is None:
        buf = bytes(c for y in range(h) for x in range(w) for c in expected_fn(x, y))
        _FRAME_CACHE[key] = buf
    return buf


def _old_frame_bytes(w: int, h: int) -> bytes:
    return _expected_bytes(w, h, _expected_old)


def _expected_old(x: int, y: int):
    return pattern_pixel(FRAME_OLD, x, y)


def compare(w, h, body, expected_fn):
    """Compare every pixel; return a classification of the mismatch."""
    total = w * h
    expected_body = _expected_bytes(w, h, expected_fn)
    if body == expected_body:
        return {
            "width": w,
            "height": h,
            "pixels": total,
            "mismatches": 0,
            "old_frame_pixels": 0,
            "kind": "match",
            "first_mismatch": None,
        }
    old_body = _old_frame_bytes(w, h)
    if body == old_body:
        first_bad = None
        for y in range(h):
            row = y * w * 3
            for x in range(w):
                off = row + x * 3
                if body[off:off + 3] != expected_body[off:off + 3]:
                    first_bad = {
                        "x": x, "y": y,
                        "got": list(body[off:off + 3]),
                        "expected": list(expected_body[off:off + 3]),
                    }
                    break
            if first_bad is not None:
                break
        if first_bad is not None:
            return {
                "width": w,
                "height": h,
                "pixels": total,
                "mismatches": total,
                "old_frame_pixels": total,
                "kind": "the whole screen still shows the OLD frame",
                "first_mismatch": first_bad,
            }
    mismatches = 0
    old_matches = 0
    first_bad = None
    for y in range(h):
        row = y * w * 3
        for x in range(w):
            off = row + x * 3
            got = body[off:off + 3]
            exp = expected_body[off:off + 3]
            if got == exp:
                continue
            mismatches += 1
            if first_bad is None:
                first_bad = {"x": x, "y": y, "got": list(got), "expected": list(exp)}
            if got == old_body[off:off + 3]:
                old_matches += 1
    kind = "match"
    # "the whole screen still shows the OLD frame" has to be checked
    # FIRST: when every pixel is the old frame, every pixel mismatches
    # as well, so the "mismatches == total" test below would swallow
    # this classification and the report would say "nothing matches".
    if old_matches == total:
        kind = "the whole screen still shows the OLD frame"
    elif mismatches == total:
        kind = "nothing matches the expected frame"
    elif mismatches:
        kind = "partial mismatch"
    return {
        "width": w,
        "height": h,
        "pixels": total,
        "mismatches": mismatches,
        "old_frame_pixels": old_matches,
        "kind": kind,
        "first_mismatch": first_bad,
    }


def wait_for_line(session: MachineSession, needle: str, timeout: float):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        data = session.text
        if needle in data:
            for line in data.splitlines():
                if needle in line:
                    return line
        if session.proc is not None and session.proc.poll() is not None:
            break
        time.sleep(0.2)
    return None


def parse_kv(line):
    out = {}
    for part in line.split():
        if "=" in part:
            k, v = part.split("=", 1)
            out[k] = v
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--disk", required=True)
    ap.add_argument("--ovmf", required=True)
    ap.add_argument("--accel", default="kvm", choices=["kvm", "tcg"])
    ap.add_argument("--out", default="/tmp/fb-pixel")
    ap.add_argument("--timeout", type=int, default=240)
    ap.add_argument("--smp", default="2")
    ap.add_argument("--mem", default="512M")
    ap.add_argument("--build-dir", default=None)
    ap.add_argument("--profile", default="x86_64-clang")
    args = ap.parse_args()

    os.makedirs(args.out, exist_ok=True)
    stamp = time.strftime("%Y%m%d-%H%M%S")
    result_path = os.path.join(args.out, "result-%s.json" % stamp)
    build_dir = args.build_dir or os.environ.get("OS01_BUILD_DIR")
    profile_name = args.profile or os.environ.get("PROFILE") or "x86_64-clang"
    archive = RunArchive.create(build_dir, SUITE) if build_dir else None
    run_dir = archive.run_dir if archive is not None else Path(args.out) / f"run-{stamp}"

    extra = [
        "-netdev", "user,id=net0", "-device", "e1000,netdev=net0",
        "-device", "qemu-xhci,id=xhci", "-device", "usb-tablet,bus=xhci.0",
    ]
    if args.accel == "kvm":
        extra = ["-accel", "kvm", *extra]

    mp = MachineProfile(
        arch="x86_64",
        machine="q35",
        firmware=args.ovmf,
        image=args.disk,
        cpus=int(args.smp),
        memory=args.mem,
        snapshot=False,
        extra_qemu_args=extra,
    )
    session = MachineSession(mp, run_dir=run_dir, timeout_s=float(args.timeout))
    started = time.monotonic()
    rc = 1
    status = "FAIL"
    result = {"command": session.build_command(), "accel": args.accel,
              "serial_log": str(session.serial_log)}
    try:
        session.start()
        result["command"] = session.argv
        line = wait_for_line(session, "FULL_DONE", args.timeout)
        if line is None:
            result["error"] = "no FULL_DONE marker within %ds" % args.timeout
            result["serial_tail"] = session.text[-4000:]
            status = "TIMEOUT"
            rc = finish(result, result_path)
            return rc

        kv = parse_kv(line)
        width = int(kv["width"])
        height = int(kv["height"])
        result["full_marker"] = line.strip()
        result["width"] = width
        result["height"] = height
        if width <= 0 or height <= 0:
            result["error"] = ("guest reported a non-positive display size "
                               "%dx%d" % (width, height))
            rc = finish(result, result_path)
            return rc

        qmp = session.qmp
        if qmp is None:
            result["error"] = "QMP socket not connected"
            status = "ERROR"
            rc = finish(result, result_path)
            return rc

        full = dump_and_compare(qmp, args.out, "full", stamp, expected_full)
        if "error" in full:
            result["error"] = full["error"]
            return finish(result, result_path)
        result["full"] = full
        result["ppm_size"] = [full.get("width"), full.get("height")]

        # ── the screendump must cover the whole display ──
        # The comparison range is decided by the PPM's own header, so a
        # cropped picture would silently shrink the acceptance area.
        # The screenshot therefore has to match the size the guest
        # reported, and both the expected and the actual size are kept
        # in the result.
        result["full_dimensions"] = {
            "expected": [width, height],
            "actual": [full.get("width"), full.get("height")],
        }
        result["full_dimensions"]["ok"] = (
            result["full_dimensions"]["actual"] ==
            result["full_dimensions"]["expected"])

        # ── the rect step ──
        line = wait_for_line(session, "RECT_DONE", args.timeout)
        if line is None:
            result["error"] = "no RECT_DONE marker within %ds" % args.timeout
            return finish(result, result_path)
        result["rect_marker"] = line.strip()

        rkv = parse_kv(line)
        rect_mode_w = int(rkv["width"])
        rect_mode_h = int(rkv["height"])
        rect_x = int(rkv["x"])
        rect_y = int(rkv["y"])
        rect_w = int(rkv["w"])
        rect_h = int(rkv["h"])

        geom = {
            "reported": {"x": rect_x, "y": rect_y, "w": rect_w, "h": rect_h},
            "expected": {"x": RECT_X, "y": RECT_Y, "w": RECT_W, "h": RECT_H},
            "same_display_mode": (rect_mode_w == width and rect_mode_h == height),
            "inside_display": (rect_w > 0 and rect_h > 0 and rect_x >= 0 and
                               rect_y >= 0 and rect_x + rect_w <= width and
                               rect_y + rect_h <= height),
        }
        geom["matches_contract"] = (geom["reported"] == geom["expected"])
        geom["ok"] = (geom["same_display_mode"] and geom["inside_display"] and
                      geom["matches_contract"])
        result["rect_geometry"] = geom

        rect = dump_and_compare(qmp, args.out, "rect", stamp, expected_after_rect)
        if "error" in rect:
            result["error"] = rect["error"]
            return finish(result, result_path)
        result["rect"] = rect

        result["rect_dimensions"] = {
            "expected": [width, height],
            "actual": [rect.get("width"), rect.get("height")],
        }
        result["rect_dimensions"]["ok"] = (
            result["rect_dimensions"]["actual"] ==
            result["rect_dimensions"]["expected"])

        # ── the batch step (spec 2026-11-19): two rects, one ioctl ──
        line = wait_for_line(session, "BATCH_DONE", args.timeout)
        if line is None:
            result["error"] = "no BATCH_DONE marker within %ds" % args.timeout
            return finish(result, result_path)
        result["batch_marker"] = line.strip()
        rkv = parse_kv(line)
        bat = {
            "reported": {
                "r0": [int(v) for v in rkv["r0"].split(",")],
                "r1": [int(v) for v in rkv["r1"].split(",")],
            },
            "expected": {
                "r0": [BAT_X0, BAT_Y0, BAT_W0, BAT_H0],
                "r1": [BAT_X1, BAT_Y1, BAT_W1, BAT_H1],
            },
        }
        bat["ok"] = (bat["reported"]["r0"] == bat["expected"]["r0"] and
                     bat["reported"]["r1"] == bat["expected"]["r1"])
        result["batch_geometry"] = bat

        batch = dump_and_compare(qmp, args.out, "batch", stamp,
                                 expected_after_batch)
        if "error" in batch:
            result["error"] = batch["error"]
            return finish(result, result_path)
        result["batch"] = batch

        result["batch_dimensions"] = {
            "expected": [width, height],
            "actual": [batch.get("width"), batch.get("height")],
        }
        result["batch_dimensions"]["ok"] = (
            result["batch_dimensions"]["actual"] ==
            result["batch_dimensions"]["expected"])

        ok = (result["full_dimensions"]["ok"] and
              result["rect_dimensions"]["ok"] and
              result["rect_geometry"]["ok"] and
              result["batch_dimensions"]["ok"] and
              result["batch_geometry"]["ok"] and
              result["full"]["mismatches"] == 0 and
              result["rect"]["mismatches"] == 0 and
              result["batch"]["mismatches"] == 0)

        reasons = []
        if not result["full_dimensions"]["ok"]:
            reasons.append(
                "full screendump is %sx%s but the guest display is %dx%d" % (
                    result["full_dimensions"]["actual"][0],
                    result["full_dimensions"]["actual"][1], width, height))
        if not result["rect_dimensions"]["ok"]:
            reasons.append(
                "rect screendump is %sx%s but the guest display is %dx%d" % (
                    result["rect_dimensions"]["actual"][0],
                    result["rect_dimensions"]["actual"][1], width, height))
        if not result["rect_geometry"]["ok"]:
            reasons.append(
                "rect geometry %s is not usable (same display mode: %s, "
                "inside display: %s, matches contract: %s)" % (
                    geom["reported"], geom["same_display_mode"],
                    geom["inside_display"], geom["matches_contract"]))
        if result["full"]["mismatches"]:
            reasons.append("full frame: %d/%d pixels differ (%s)" % (
                result["full"]["mismatches"], result["full"]["pixels"],
                result["full"]["kind"]))
        if result["rect"]["mismatches"]:
            reasons.append("rect frame: %d/%d pixels differ (%s)" % (
                result["rect"]["mismatches"], result["rect"]["pixels"],
                result["rect"]["kind"]))
        if not result["batch_dimensions"]["ok"]:
            reasons.append(
                "batch screendump is %sx%s but the guest display is %dx%d" % (
                    result["batch_dimensions"]["actual"][0],
                    result["batch_dimensions"]["actual"][1], width, height))
        if not result["batch_geometry"]["ok"]:
            reasons.append("batch geometry %s does not match the contract %s"
                           % (result["batch_geometry"]["reported"],
                              result["batch_geometry"]["expected"]))
        if result["batch"]["mismatches"]:
            reasons.append("batch frame: %d/%d pixels differ (%s)" % (
                result["batch"]["mismatches"], result["batch"]["pixels"],
                result["batch"]["kind"]))
        result["fail_reasons"] = reasons

        result["verdict"] = "PASS" if ok else "FAIL"
        status = "PASS" if ok else "FAIL"
        rc = finish(result, result_path, ok)
        return rc
    finally:
        session.stop()
        if archive is not None:
            mem_mib = int(str(args.mem).rstrip("Mm"))
            write_suite_report(
                archive,
                suite=SUITE,
                argv=session.argv or sys.argv,
                profile=profile_name,
                session=session,
                started_monotonic=started,
                status=status,
                runner_exit_code=rc,
                cpu=int(args.smp),
                memory_mib=mem_mib,
                firmware=args.ovmf,
                image=args.disk,
                errors=list(result.get('fail_reasons', [])) or ([result['error']] if 'error' in result else []),
                proto_version=2,
            )
        session.close()


def finish(result, path, ok=False):
    result["ok"] = bool(ok)
    with open(path, "w") as fh:
        json.dump(result, fh, indent=2)
    print(json.dumps({k: v for k, v in result.items()
                      if k not in ("command", "serial_tail")}, indent=2))
    print("RESULT: %s  (%s)" % (result.get("verdict", "ERROR"), path))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
