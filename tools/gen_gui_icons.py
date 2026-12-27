#!/usr/bin/env python3
"""
tools/gen_gui_icons.py — Build-time 22-Icon Alpha Mask Generator (GUI-6A)

Reads the 22 Material Symbols-style 24x24 SVGs from assets/icons/<name>.svg,
rasterizes each at 16x16 and 24x24 (4x supersampled anti-aliased alpha mask),
and emits libgfx/generated/gfx_icons_data.h with flat uint8_t[] arrays
(zero pointer arrays, 18,304 bytes total, PIE-clean on x86_64 and aarch64).

Usage:
    python3 tools/gen_gui_icons.py          # regenerate header
    python3 tools/gen_gui_icons.py --check  # verify committed header has no drift
"""

import argparse
import math
import os
import re
import sys
import xml.etree.ElementTree as ET
from PIL import Image, ImageDraw

ICONS = [
    "terminal",
    "monitor",
    "files",
    "packages",
    "settings",
    "apps",
    "overview",
    "split",
    "wifi",
    "ssh",
    "usb",
    "sun",
    "moon",
    "brightness",
    "volume",
    "search",
    "close",
    "minimize",
    "maximize",
    "restore",
    "power",
    "editor",
]

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SVG_DIR = os.path.join(REPO_ROOT, "assets", "icons")
OUT_HEADER = os.path.join(REPO_ROOT, "libgfx", "generated", "gfx_icons_data.h")


def _f(val, default=0.0):
    if val is None:
        return default
    return float(val)


def _draw_thick_line(draw, x1, y1, x2, y2, width, fill=255):
    draw.line([(x1, y1), (x2, y2)], fill=fill, width=max(1, int(round(width))))
    r = width / 2.0
    if r >= 0.8:
        draw.ellipse([x1 - r, y1 - r, x1 + r, y1 + r], fill=fill)
        draw.ellipse([x2 - r, y2 - r, x2 + r, y2 + r], fill=fill)


def _render_svg_to_alpha(svg_path, size_px):
    """Rasterize simple 24x24 geometric SVG using 4x supersampling via Pillow."""
    ss = 4
    w = size_px * ss
    scale = w / 24.0
    img = Image.new("L", (w, w), 0)
    draw = ImageDraw.Draw(img)

    tree = ET.parse(svg_path)
    root = tree.getroot()

    for elem in root.iter():
        tag = elem.tag.split("}")[-1]
        if tag in ("svg", "g", "title", "desc", "defs"):
            continue
        stroke = elem.attrib.get("stroke", "none")
        fill = elem.attrib.get("fill", "none")
        sw = _f(elem.attrib.get("stroke-width"), 2.0) * scale
        has_fill = fill not in ("none", "", "transparent")
        has_stroke = stroke not in ("none", "", "transparent")

        if tag == "rect":
            x = _f(elem.attrib.get("x")) * scale
            y = _f(elem.attrib.get("y")) * scale
            rw = _f(elem.attrib.get("width")) * scale
            rh = _f(elem.attrib.get("height")) * scale
            rx = _f(elem.attrib.get("rx")) * scale
            box = [x, y, x + rw, y + rh]
            if rx > 0.5:
                if has_fill:
                    draw.rounded_rectangle(box, radius=rx, fill=255)
                if has_stroke:
                    draw.rounded_rectangle(box, radius=rx, outline=255, width=max(1, int(round(sw))))
            else:
                if has_fill:
                    draw.rectangle(box, fill=255)
                if has_stroke:
                    draw.rectangle(box, outline=255, width=max(1, int(round(sw))))

        elif tag == "circle":
            cx = _f(elem.attrib.get("cx")) * scale
            cy = _f(elem.attrib.get("cy")) * scale
            r = _f(elem.attrib.get("r")) * scale
            box = [cx - r, cy - r, cx + r, cy + r]
            if has_fill:
                draw.ellipse(box, fill=255)
            if has_stroke:
                draw.ellipse(box, outline=255, width=max(1, int(round(sw))))

        elif tag == "line":
            x1 = _f(elem.attrib.get("x1")) * scale
            y1 = _f(elem.attrib.get("y1")) * scale
            x2 = _f(elem.attrib.get("x2")) * scale
            y2 = _f(elem.attrib.get("y2")) * scale
            if has_stroke or not has_fill:
                _draw_thick_line(draw, x1, y1, x2, y2, sw)

        elif tag in ("polyline", "polygon"):
            pts_raw = re.findall(r"[-+]?\d*\.?\d+", elem.attrib.get("points", ""))
            pts = [(float(pts_raw[i]) * scale, float(pts_raw[i + 1]) * scale)
                   for i in range(0, len(pts_raw) - 1, 2)]
            if len(pts) >= 2:
                if tag == "polygon" and has_fill:
                    draw.polygon(pts, fill=255)
                if has_stroke:
                    for i in range(len(pts) - 1):
                        _draw_thick_line(draw, pts[i][0], pts[i][1], pts[i + 1][0], pts[i + 1][1], sw)
                    if tag == "polygon":
                        _draw_thick_line(draw, pts[-1][0], pts[-1][1], pts[0][0], pts[0][1], sw)

        elif tag == "arc":
            # Custom helper tag supported for crisp arcs (wifi / power / moon)
            cx = _f(elem.attrib.get("cx")) * scale
            cy = _f(elem.attrib.get("cy")) * scale
            r = _f(elem.attrib.get("r")) * scale
            start = _f(elem.attrib.get("start"))
            end = _f(elem.attrib.get("end"))
            steps = 32
            pts = []
            for k in range(steps + 1):
                deg = start + (end - start) * (k / steps)
                rad = math.radians(deg)
                pts.append((cx + r * math.cos(rad), cy + r * math.sin(rad)))
            for i in range(len(pts) - 1):
                _draw_thick_line(draw, pts[i][0], pts[i][1], pts[i + 1][0], pts[i + 1][1], sw)

    out = img.resize((size_px, size_px), Image.Resampling.BOX)
    return list(out.getdata())


def format_c_array(name, data):
    lines = [f"static const uint8_t {name}[{len(data)}] = {{"]
    for i in range(0, len(data), 16):
        chunk = data[i:i + 16]
        lines.append("    " + ", ".join(f"{v:3d}u" for v in chunk) + ",")
    lines.append("};")
    return "\n".join(lines)


def generate_header():
    data16 = []
    data24 = []
    for name in ICONS:
        svg_path = os.path.join(SVG_DIR, f"{name}.svg")
        if not os.path.exists(svg_path):
            raise FileNotFoundError(f"Missing SVG icon: {svg_path}")
        d16 = _render_svg_to_alpha(svg_path, 16)
        d24 = _render_svg_to_alpha(svg_path, 24)
        assert len(d16) == 16 * 16
        assert len(d24) == 24 * 24
        data16.extend(d16)
        data24.extend(d24)

    total = len(data16) + len(data24)
    assert total == 18304, f"Expected 18304 bytes, got {total}"

    parts = [
        "/* AUTO-GENERATED by tools/gen_gui_icons.py — DO NOT EDIT BY HAND.",
        f" * 22 Material 3 icons x (16x16 + 24x24) 8-bit Alpha Masks = {total} bytes.",
        " * Flat uint8_t[] arrays only (zero pointer arrays, PIE-clean).",
        " */",
        "#ifndef _LIBGFX_GENERATED_ICONS_DATA_H",
        "#define _LIBGFX_GENERATED_ICONS_DATA_H",
        "",
        "#include <stdint.h>",
        "",
        f"#define GFX_ICON_ATLAS_COUNT {len(ICONS)}",
        "#define GFX_ICON_STRIDE_16   256u",
        "#define GFX_ICON_STRIDE_24   576u",
        f"#define GFX_ICON_ATLAS_BYTES {total}u",
        "",
        format_c_array("g_gfx_icon_alpha_16", data16),
        "",
        format_c_array("g_gfx_icon_alpha_24", data24),
        "",
        "#endif /* _LIBGFX_GENERATED_ICONS_DATA_H */",
        "",
    ]
    return "\n".join(parts)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true", help="Check committed header matches generator")
    args = ap.parse_args()

    content = generate_header()
    if args.check:
        if not os.path.exists(OUT_HEADER):
            print(f"ERROR: {OUT_HEADER} does not exist", file=sys.stderr)
            return 1
        with open(OUT_HEADER, "r", encoding="utf-8") as f:
            existing = f.read()
        if existing != content:
            print(f"ERROR: {OUT_HEADER} is out of date; run tools/gen_gui_icons.py", file=sys.stderr)
            return 1
        print(f"gen_gui_icons: OK ({len(ICONS)} icons, 18304 bytes)")
        return 0

    os.makedirs(os.path.dirname(OUT_HEADER), exist_ok=True)
    with open(OUT_HEADER, "w", encoding="utf-8") as f:
        f.write(content)
    print(f"Generated {OUT_HEADER} ({len(ICONS)} icons, 18304 bytes)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
