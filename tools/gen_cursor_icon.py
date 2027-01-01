#!/usr/bin/env python3
"""gen_cursor_icon.py — 把箭头源图缩放成 libgfx 的 ARGB8888 光标资源。

用法::

    python3 tools/gen_cursor_icon.py            # 重写生成物
    python3 tools/gen_cursor_icon.py --check    # 校验生成物与生成器一致（CI 用）

算法见 docs/superpowers/specs/2026-10-24-gui-3-pointer-and-wallpaper-design.md
§4.2：

    第 0 步  用 alpha > 128 的像素定出本体 bbox 并裁剪
    第 1 步  剔投影：alpha <= 128 的像素不参与剪影
    第 2 步  按整数亮度拆成填充区 / 描边区两张覆盖图
    第 3 步  两张覆盖图各自面积加权缩放到 16x24 / 20x30 / 24x36 / 32x48
    第 4 步  合成：alpha = 两区覆盖之和，颜色按覆盖占比归属

只依赖标准库（zlib + struct 自带 PNG 解码），不引入第三方依赖。
"""

from __future__ import annotations

import argparse
import math
import os
import struct
import sys
import zlib
from typing import List, Optional, Tuple

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC_PNG = os.path.join(REPO_ROOT, "libgfx", "assets", "cursor-arrow.png")
OUT_C = os.path.join(REPO_ROOT, "libgfx", "gfx_cursor_icon.c")
OUT_GOLDEN = os.path.join(REPO_ROOT, "libgfx", "assets", "cursor-arrow-16x24.txt")

ICON_W = 16
ICON_H = 24

# HiDPI 4 档光标尺寸（与 wm_scale_index() 顺序一致：100%, 125%, 150%, 200%）
SCALED_SIZES: Tuple[Tuple[int, int, int], ...] = (
    (100, 16, 24),
    (125, 20, 30),
    (150, 24, 36),
    (200, 32, 48),
)

# 图标烘焙的调色板：填充 #1A1C1E / 描边 #FDFCFF。
# 一深一浅 —— 浅底显黑、深底显白（spec §4.3）。
FILL_RGB = 0x1A1C1E
OUTLINE_RGB = 0xFDFCFF

ALPHA_BODY = 128   # alpha > 128 属于箭头本体
LUMA_SPLIT = 128   # 亮度 < 128 属于填充区

Pixel = Tuple[int, int, int, int]
Mask = List[List[int]]
Coverage = List[List[float]]


class PngError(Exception):
    """PNG 解析失败。"""


def _paeth(a: int, b: int, c: int) -> int:
    p = a + b - c
    pa = abs(p - a)
    pb = abs(p - b)
    pc = abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    if pb <= pc:
        return b
    return c


def decode_png(path: str) -> Tuple[int, int, List[List[Pixel]]]:
    """解一个 8 bit、非隔行的 PNG，返回 (w, h, pixels)。

    支持 color type 2（RGB）与 6（RGBA）。其它组合直接报错 —— 生成器的
    输入是固定的源图，不需要更宽的兼容面。
    """
    with open(path, "rb") as handle:
        data = handle.read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise PngError("not a PNG file: %s" % path)

    width = height = 0
    depth = color_type = 0
    idat = bytearray()
    offset = 8
    while offset + 8 <= len(data):
        (length,) = struct.unpack(">I", data[offset:offset + 4])
        kind = data[offset + 4:offset + 8]
        body = data[offset + 8:offset + 8 + length]
        offset += 12 + length
        if kind == b"IHDR":
            width, height, depth, color_type, _c, _f, interlace = struct.unpack(
                ">IIBBBBB", body)
            if depth != 8:
                raise PngError("only 8 bit PNG is supported, got %d" % depth)
            if interlace != 0:
                raise PngError("interlaced PNG is not supported")
            if color_type not in (2, 6):
                raise PngError(
                    "only color type 2/6 is supported, got %d" % color_type)
        elif kind == b"IDAT":
            idat += body
        elif kind == b"IEND":
            break

    if width == 0:
        raise PngError("PNG without IHDR: %s" % path)

    channels = 3 if color_type == 2 else 4
    stride = width * channels
    raw = zlib.decompress(bytes(idat))
    if len(raw) != (stride + 1) * height:
        raise PngError("PNG payload size mismatch: %s" % path)

    pixels: List[List[Pixel]] = []
    previous = bytearray(stride)
    pos = 0
    for _ in range(height):
        filt = raw[pos]
        pos += 1
        line = bytearray(raw[pos:pos + stride])
        pos += stride
        if filt == 1:
            for i in range(channels, stride):
                line[i] = (line[i] + line[i - channels]) & 0xFF
        elif filt == 2:
            for i in range(stride):
                line[i] = (line[i] + previous[i]) & 0xFF
        elif filt == 3:
            for i in range(stride):
                left = line[i - channels] if i >= channels else 0
                line[i] = (line[i] + ((left + previous[i]) >> 1)) & 0xFF
        elif filt == 4:
            for i in range(stride):
                left = line[i - channels] if i >= channels else 0
                up = previous[i]
                upleft = previous[i - channels] if i >= channels else 0
                line[i] = (line[i] + _paeth(left, up, upleft)) & 0xFF
        elif filt != 0:
            raise PngError("unknown PNG filter %d" % filt)
        row: List[Pixel] = []
        for x in range(width):
            base = x * channels
            alpha = line[base + 3] if channels == 4 else 255
            row.append((line[base], line[base + 1], line[base + 2], alpha))
        pixels.append(row)
        previous = line

    return width, height, pixels


def luma(rgb: Tuple[int, int, int]) -> int:
    """整数亮度（0..255）。"""
    r, g, b = rgb
    return (r * 299 + g * 587 + b * 114) // 1000


def body_bbox(pixels: List[List[Pixel]]) -> Tuple[int, int, int, int]:
    """本体 bbox：alpha > ALPHA_BODY 的像素集合的外接矩形。"""
    xs: List[int] = []
    ys: List[int] = []
    for y, row in enumerate(pixels):
        for x, pixel in enumerate(row):
            if pixel[3] > ALPHA_BODY:
                xs.append(x)
                ys.append(y)
    if not xs:
        raise PngError("the source PNG has no opaque body")
    return min(xs), min(ys), max(xs), max(ys)


def crop(pixels: List[List[Pixel]], bbox: Tuple[int, int, int, int]) -> List[List[Pixel]]:
    """按 bbox 裁剪。"""
    x0, y0, x1, y1 = bbox
    return [row[x0:x1 + 1] for row in pixels[y0:y1 + 1]]


def split_masks(body: List[List[Pixel]]) -> Tuple[Mask, Mask]:
    """拆成填充区 / 描边区两张 0/1 覆盖图。"""
    fill: Mask = []
    outline: Mask = []
    for row in body:
        frow: List[int] = []
        orow: List[int] = []
        for (r, g, b, a) in row:
            solid = a > ALPHA_BODY
            dark = luma((r, g, b)) < LUMA_SPLIT
            frow.append(1 if (solid and dark) else 0)
            orow.append(1 if (solid and not dark) else 0)
        fill.append(frow)
        outline.append(orow)
    return fill, outline


def resize_coverage(mask: Mask, dst_w: int, dst_h: int) -> Coverage:
    """面积加权缩放：每格返回覆盖占比 ∈ [0,1]。

    输出像素 (i, j) 的足迹是源图矩形
    [i*src_w/dst_w, (i+1)*src_w/dst_w) x [j*src_h/dst_h, (j+1)*src_h/dst_h)；
    落在足迹内的源像素按**重叠面积**加权累加。
    """
    src_h = len(mask)
    src_w = len(mask[0])
    out: Coverage = [[0.0] * dst_w for _ in range(dst_h)]
    step_x = src_w / dst_w
    step_y = src_h / dst_h
    for j in range(dst_h):
        y0 = j * step_y
        y1 = (j + 1) * step_y
        for i in range(dst_w):
            x0 = i * step_x
            x1 = (i + 1) * step_x
            area = 0.0
            for r in range(int(y0), min(int(y1) + 1, src_h)):
                oy = min(y1, r + 1) - max(y0, float(r))
                if oy <= 0.0:
                    continue
                mrow = mask[r]
                for c in range(int(x0), min(int(x1) + 1, src_w)):
                    if not mrow[c]:
                        continue
                    ox = min(x1, c + 1) - max(x0, float(c))
                    if ox <= 0.0:
                        continue
                    area += ox * oy
            out[j][i] = area / (step_x * step_y)
    return out


def _blend_rgb(c0: int, c1: int, t: float) -> int:
    """线性混合两个 24-bit RGB 颜色：t=0 返回 c0，t=1 返回 c1。"""
    r0, g0, b0 = (c0 >> 16) & 0xFF, (c0 >> 8) & 0xFF, c0 & 0xFF
    r1, g1, b1 = (c1 >> 16) & 0xFF, (c1 >> 8) & 0xFF, c1 & 0xFF
    r = int(round(r0 + (r1 - r0) * t))
    g = int(round(g0 + (g1 - g0) * t))
    b = int(round(b0 + (b1 - b0) * t))
    return (r << 16) | (g << 8) | b


def compose(fill_cov: Coverage, outline_cov: Coverage,
            dst_w: int = ICON_W, dst_h: int = ICON_H) -> List[int]:
    """合成 dst_w x dst_h 的 ARGB8888 像素（0xAARRGGBB）。"""
    pixels: List[int] = []
    for j in range(dst_h):
        for i in range(dst_w):
            cf = fill_cov[j][i]
            co = outline_cov[j][i]
            total = cf + co
            if total <= 0.0:
                pixels.append(FILL_RGB)
                continue
            alpha = int(round(min(1.0, total) * 255))
            if alpha == 0:
                pixels.append(FILL_RGB)
                continue
            if cf <= 0.0:
                rgb = OUTLINE_RGB
            elif co <= 0.0:
                rgb = FILL_RGB
            else:
                rgb = _blend_rgb(FILL_RGB, OUTLINE_RGB, co / total)
            # 打包成 0xAARRGGBB：alpha 占最高字节，RGB 占低 24 位。
            pixels.append((alpha << 24) | rgb)
    return pixels


def golden_rows(pixels: List[int]) -> List[str]:
    """黄金图每格的字符：'.' 透明 / 'F' 填充 / 'O' 描边 / 'a' 抗锯齿。"""
    rows: List[str] = []
    for j in range(ICON_H):
        row: List[str] = []
        for i in range(ICON_W):
            value = pixels[j * ICON_W + i]
            alpha = (value >> 24) & 0xFF
            rgb = value & 0xFFFFFF
            if alpha == 0:
                row.append(".")
            elif alpha == 255 and rgb == FILL_RGB:
                row.append("F")
            elif alpha == 255 and rgb == OUTLINE_RGB:
                row.append("O")
            else:
                row.append("a")
        rows.append("".join(row))
    return rows



# 额外 8 种系统光标（100% 20x20, 125% 25x25, 150% 30x30, 200% 40x40）
PROCEDURAL_SIZES: Tuple[Tuple[int, int, int], ...] = (
    (100, 20, 20),
    (125, 25, 25),
    (150, 30, 30),
    (200, 40, 40),
)

SHAPE_SPECS: Tuple[Tuple[str, str], ...] = (
    ("arrow", "GFX_CURSOR_SHAPE_ARROW"),
    ("text", "GFX_CURSOR_SHAPE_TEXT"),
    ("pointer", "GFX_CURSOR_SHAPE_POINTER"),
    ("resize_nwse", "GFX_CURSOR_SHAPE_RESIZE_NWSE"),
    ("resize_nesw", "GFX_CURSOR_SHAPE_RESIZE_NESW"),
    ("resize_ew", "GFX_CURSOR_SHAPE_RESIZE_EW"),
    ("resize_ns", "GFX_CURSOR_SHAPE_RESIZE_NS"),
    ("move", "GFX_CURSOR_SHAPE_MOVE"),
    ("not_allowed", "GFX_CURSOR_SHAPE_NOT_ALLOWED"),
)

OUTLINE_WIDTH = 1.05
SUPERSAMPLE = 8
MAX_CURSOR_DIM = 64


def _sdf_box(x: float, y: float, x0: float, y0: float, x1: float, y1: float) -> float:
    cx = 0.5 * (x0 + x1)
    cy = 0.5 * (y0 + y1)
    hx = 0.5 * (x1 - x0)
    hy = 0.5 * (y1 - y0)
    dx = abs(x - cx) - hx
    dy = abs(y - cy) - hy
    out_d = math.hypot(max(dx, 0.0), max(dy, 0.0))
    in_d = min(max(dx, dy), 0.0)
    return out_d + in_d


def _sdf_segment(x: float, y: float, ax: float, ay: float,
                 bx: float, by: float, r: float) -> float:
    pax = x - ax
    pay = y - ay
    bax = bx - ax
    bay = by - ay
    denom = bax * bax + bay * bay
    if denom <= 1e-12:
        return math.hypot(pax, pay) - r
    t = max(0.0, min(1.0, (pax * bax + pay * bay) / denom))
    return math.hypot(pax - bax * t, pay - bay * t) - r


def _sdf_triangle(x: float, y: float,
                  ax: float, ay: float,
                  bx: float, by: float,
                  cx: float, cy: float) -> float:
    e0x, e0y = bx - ax, by - ay
    e1x, e1y = cx - bx, cy - by
    e2x, e2y = ax - cx, ay - cy
    v0x, v0y = x - ax, y - ay
    v1x, v1y = x - bx, y - by
    v2x, v2y = x - cx, y - cy

    def edge_dist2(ex: float, ey: float, vx: float, vy: float) -> float:
        t = max(0.0, min(1.0, (vx * ex + vy * ey) / (ex * ex + ey * ey)))
        dx = vx - ex * t
        dy = vy - ey * t
        return dx * dx + dy * dy

    d = math.sqrt(min(
        edge_dist2(e0x, e0y, v0x, v0y),
        edge_dist2(e1x, e1y, v1x, v1y),
        edge_dist2(e2x, e2y, v2x, v2y),
    ))
    c0 = e0x * v0y - e0y * v0x
    c1 = e1x * v1y - e1y * v1x
    c2 = e2x * v2y - e2y * v2x
    inside = (c0 >= 0.0 and c1 >= 0.0 and c2 >= 0.0) or (
        c0 <= 0.0 and c1 <= 0.0 and c2 <= 0.0)
    return -d if inside else d


def _sdf_ring(x: float, y: float, cx: float, cy: float,
              r_in: float, r_out: float) -> float:
    dist = math.hypot(x - cx, y - cy)
    r_mid = 0.5 * (r_in + r_out)
    half_w = 0.5 * (r_out - r_in)
    return abs(dist - r_mid) - half_w


def _shape_sdf(shape: str, x: float, y: float) -> float:
    if shape == "text":
        stem = _sdf_box(x, y, 9.2, 2.8, 10.8, 17.2)
        top = _sdf_box(x, y, 6.2, 2.2, 13.8, 3.6)
        bot = _sdf_box(x, y, 6.2, 16.4, 13.8, 17.8)
        return min(stem, top, bot)
    if shape == "pointer":
        f_idx = _sdf_segment(x, y, 7.0, 2.5, 7.0, 11.4, 1.32)
        f_mid = _sdf_segment(x, y, 9.6, 6.4, 9.6, 11.4, 1.24)
        f_rng = _sdf_segment(x, y, 12.1, 7.2, 12.1, 11.4, 1.18)
        f_pnk = _sdf_segment(x, y, 14.4, 8.3, 14.4, 12.0, 1.08)
        thumb = _sdf_segment(x, y, 3.9, 9.9, 6.6, 13.2, 1.28)
        palm = _sdf_box(x, y, 6.6, 10.6, 14.1, 15.6) - 1.2
        wrist = _sdf_box(x, y, 6.8, 15.0, 14.2, 17.4) - 0.5
        return min(f_idx, f_mid, f_rng, f_pnk, thumb, palm, wrist)
    if shape == "resize_ew":
        shaft = _sdf_box(x, y, 5.8, 9.1, 14.2, 10.9)
        left = _sdf_triangle(x, y, 2.0, 10.0, 6.5, 6.0, 6.5, 14.0)
        right = _sdf_triangle(x, y, 18.0, 10.0, 13.5, 6.0, 13.5, 14.0)
        return min(shaft, left, right)
    if shape == "resize_ns":
        return _shape_sdf("resize_ew", y, x)
    if shape == "resize_nwse":
        shaft = _sdf_segment(x, y, 5.4, 5.4, 14.6, 14.6, 0.98)
        tl = _sdf_triangle(x, y, 2.9, 2.9, 9.1, 3.3, 3.3, 9.1)
        br = _sdf_triangle(x, y, 17.1, 17.1, 10.9, 16.7, 16.7, 10.9)
        return min(shaft, tl, br)
    if shape == "resize_nesw":
        return _shape_sdf("resize_nwse", 20.0 - x, y)
    if shape == "move":
        h_shaft = _sdf_box(x, y, 5.3, 9.15, 14.7, 10.85)
        v_shaft = _sdf_box(x, y, 9.15, 5.3, 10.85, 14.7)
        t_head = _sdf_triangle(x, y, 10.0, 2.0, 6.8, 5.8, 13.2, 5.8)
        b_head = _sdf_triangle(x, y, 10.0, 18.0, 6.8, 14.2, 13.2, 14.2)
        l_head = _sdf_triangle(x, y, 2.0, 10.0, 5.8, 6.8, 5.8, 13.2)
        r_head = _sdf_triangle(x, y, 18.0, 10.0, 14.2, 6.8, 14.2, 13.2)
        return min(h_shaft, v_shaft, t_head, b_head, l_head, r_head)
    if shape == "not_allowed":
        ring = _sdf_ring(x, y, 10.0, 10.0, 5.3, 7.6)
        slash = _sdf_segment(x, y, 5.2, 5.2, 14.8, 14.8, 1.12)
        return min(ring, slash)
    raise ValueError("unknown cursor shape: %s" % shape)


def _shape_hotspot(shape: str, w: int, h: int) -> Tuple[int, int]:
    if shape == "arrow":
        return (0, 0)
    if shape == "pointer":
        hx = int(round(7.0 * w / 20.0))
        hy = int(round(2.0 * h / 20.0))
        return (hx, hy)
    return (w // 2, h // 2)


def rasterize_procedural(shape: str, dst_w: int, dst_h: int) -> List[int]:
    fill_cov: Coverage = [[0.0] * dst_w for _ in range(dst_h)]
    outline_cov: Coverage = [[0.0] * dst_w for _ in range(dst_h)]
    inv_samples = 1.0 / (SUPERSAMPLE * SUPERSAMPLE)
    for j in range(dst_h):
        for i in range(dst_w):
            f_hits = 0
            o_hits = 0
            for sy in range(SUPERSAMPLE):
                ny = (j + (sy + 0.5) / SUPERSAMPLE) * (20.0 / dst_h)
                for sx in range(SUPERSAMPLE):
                    nx = (i + (sx + 0.5) / SUPERSAMPLE) * (20.0 / dst_w)
                    d = _shape_sdf(shape, nx, ny)
                    if d < 0.0:
                        f_hits += 1
                    elif d < OUTLINE_WIDTH:
                        o_hits += 1
            fill_cov[j][i] = f_hits * inv_samples
            outline_cov[j][i] = o_hits * inv_samples
    return compose(fill_cov, outline_cov, dst_w, dst_h)


CursorEntry = Tuple[int, int, int, int, int, List[int]]


def render_c_source(all_shapes: List[Tuple[str, str, List[CursorEntry]]]) -> str:
    """产出 libgfx/gfx_cursor_icon.c 的全文（9 种光标 x 4 档 HiDPI）。"""
    lines: List[str] = []
    lines.append("/*")
    lines.append(" * gfx_cursor_icon.c — 由 tools/gen_cursor_icon.py 生成，请勿手改。")
    lines.append(" *")
    lines.append(" * 源图：  libgfx/assets/cursor-arrow.png (ARROW)")
    lines.append(" * 黄金图：libgfx/assets/cursor-arrow-16x24.txt")
    lines.append(" * 其余 8 种系统指针由 tools/gen_cursor_icon.py 8x8 超采样光栅化生成。")
    lines.append(" * 调色板：填充 #1A1C1E / 描边 #FDFCFF，直通 alpha ARGB8888。")
    lines.append(" */")
    lines.append("")
    lines.append("#include <gfx_cursor_icon.h>")
    lines.append("")

    for shape_name, _enum_name, entries in all_shapes:
        for scale_pct, w, h, hx, hy, pixels in entries:
            if w <= 0 or h <= 0 or w > MAX_CURSOR_DIM or h > MAX_CURSOR_DIM:
                raise ValueError("invalid cursor dimensions %dx%d for %s" % (w, h, shape_name))
            if hx < 0 or hy < 0 or hx >= w or hy >= h:
                raise ValueError("invalid cursor hotspot (%d,%d) for %s %dx%d" % (hx, hy, shape_name, w, h))
            sym = ("gfx_cursor_pixels_%d" % scale_pct) if shape_name == "arrow" else (
                "gfx_cursor_%s_pixels_%d" % (shape_name, scale_pct))
            lines.append("static const uint32_t %s[%d * %d] = {" % (sym, w, h))
            for j in range(h):
                row = pixels[j * w:(j + 1) * w]
                lines.append("    " + " ".join("0x%08Xu," % value for value in row))
            lines.append("};")
            lines.append("")

    arrow_entries = all_shapes[0][2]
    lines.append("static const gfx_bitmap_argb8888_t gfx_cursor_icons_scaled[4] = {")
    for scale_pct, w, h, _hx, _hy, _pixels in arrow_entries:
        lines.append("    { .width = %d, .height = %d, .pixels = gfx_cursor_pixels_%d },"
                     % (w, h, scale_pct))
    lines.append("};")
    lines.append("")

    lines.append("static const gfx_cursor_icon_t gfx_cursor_icons[GFX_CURSOR_SHAPE_COUNT][4] = {")
    for shape_name, enum_name, entries in all_shapes:
        lines.append("    [%s] = {" % enum_name)
        for scale_pct, w, h, hx, hy, _pixels in entries:
            sym = ("gfx_cursor_pixels_%d" % scale_pct) if shape_name == "arrow" else (
                "gfx_cursor_%s_pixels_%d" % (shape_name, scale_pct))
            lines.append("        { .width = %d, .height = %d, .hot_x = %d, .hot_y = %d, .pixels = %s },"
                         % (w, h, hx, hy, sym))
        lines.append("    },")
    lines.append("};")
    lines.append("")

    lines.append("static uint32_t cursor_scale_index(uint32_t scale_pct)")
    lines.append("{")
    lines.append("    switch (scale_pct) {")
    lines.append("    case 125u: return 1u;")
    lines.append("    case 150u: return 2u;")
    lines.append("    case 200u: return 3u;")
    lines.append("    case 100u:")
    lines.append("    default:   return 0u;")
    lines.append("    }")
    lines.append("}")
    lines.append("")

    lines.append("const gfx_bitmap_argb8888_t *gfx_cursor_icon_get(void)")
    lines.append("{")
    lines.append("    return &gfx_cursor_icons_scaled[0];")
    lines.append("}")
    lines.append("")

    lines.append("const gfx_bitmap_argb8888_t *gfx_cursor_icon_get_scaled(uint32_t scale_pct)")
    lines.append("{")
    lines.append("    return &gfx_cursor_icons_scaled[cursor_scale_index(scale_pct)];")
    lines.append("}")
    lines.append("")

    lines.append("const gfx_cursor_icon_t *gfx_cursor_get(gfx_cursor_shape_t shape)")
    lines.append("{")
    lines.append("    return gfx_cursor_get_scaled(shape, 100u);")
    lines.append("}")
    lines.append("")

    lines.append("const gfx_cursor_icon_t *gfx_cursor_get_scaled(gfx_cursor_shape_t shape,")
    lines.append("                                               uint32_t scale_pct)")
    lines.append("{")
    lines.append("    uint32_t sidx = ((uint32_t)shape < (uint32_t)GFX_CURSOR_SHAPE_COUNT)")
    lines.append("                  ? (uint32_t)shape")
    lines.append("                  : (uint32_t)GFX_CURSOR_SHAPE_ARROW;")
    lines.append("    return &gfx_cursor_icons[sidx][cursor_scale_index(scale_pct)];")
    lines.append("}")
    lines.append("")
    return "\n".join(lines)


def render_golden(rows: List[str]) -> str:
    """产出 libgfx/assets/cursor-arrow-16x24.txt 的全文。"""
    lines: List[str] = []
    lines.append("# cursor-arrow-16x24.txt — 由 tools/gen_cursor_icon.py 生成，请勿手改。")
    lines.append("#")
    lines.append("# %d 行 x %d 列，每格一个字符：" % (ICON_H, ICON_W))
    lines.append("#   .  完全透明（alpha == 0）")
    lines.append("#   F  完全不透明的填充色（#1A1C1E）")
    lines.append("#   O  完全不透明的描边色（#FDFCFF）")
    lines.append("#   a  抗锯齿边缘（0 < alpha < 255）")
    lines.append("#")
    lines.append("# 行号从上到下，列号从左到右；左上角 (0, 0) 是光标的热点。")
    lines.append("")
    for row in rows:
        lines.append(row)
    lines.append("")
    return "\n".join(lines)


def build_outputs() -> Tuple[str, str]:
    """跑完整条流水线，返回 (c_source, golden)。"""
    _width, _height, pixels = decode_png(SRC_PNG)
    body = crop(pixels, body_bbox(pixels))
    fill, outline = split_masks(body)
    arrow_entries: List[CursorEntry] = []
    composed_100: List[int] = []
    for scale_pct, dst_w, dst_h in SCALED_SIZES:
        fill_cov = resize_coverage(fill, dst_w, dst_h)
        outline_cov = resize_coverage(outline, dst_w, dst_h)
        composed = compose(fill_cov, outline_cov, dst_w, dst_h)
        hx, hy = _shape_hotspot("arrow", dst_w, dst_h)
        arrow_entries.append((scale_pct, dst_w, dst_h, hx, hy, composed))
        if scale_pct == 100:
            composed_100 = composed

    all_shapes: List[Tuple[str, str, List[CursorEntry]]] = [
        ("arrow", "GFX_CURSOR_SHAPE_ARROW", arrow_entries),
    ]
    for shape_name, enum_name in SHAPE_SPECS[1:]:
        entries: List[CursorEntry] = []
        for scale_pct, dst_w, dst_h in PROCEDURAL_SIZES:
            composed = rasterize_procedural(shape_name, dst_w, dst_h)
            hx, hy = _shape_hotspot(shape_name, dst_w, dst_h)
            entries.append((scale_pct, dst_w, dst_h, hx, hy, composed))
        all_shapes.append((shape_name, enum_name, entries))

    return render_c_source(all_shapes), render_golden(golden_rows(composed_100))


def diff_text(expected: str, actual: str, path: str) -> Optional[str]:
    """返回第一处差异的描述；一致返回 None。"""
    if expected == actual:
        return None
    exp_lines = expected.splitlines()
    act_lines = actual.splitlines()
    for index in range(max(len(exp_lines), len(act_lines))):
        exp = exp_lines[index] if index < len(exp_lines) else "<missing>"
        act = act_lines[index] if index < len(act_lines) else "<missing>"
        if exp != act:
            return "%s line %d:\n  expected: %s\n  actual:   %s" % (
                path, index + 1, exp, act)
    return "%s differs" % path


def _read_text(path: str) -> str:
    with open(path, "r", encoding="utf-8") as handle:
        return handle.read()


def _write_text(path: str, text: str) -> None:
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as handle:
        handle.write(text)


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(
        description="生成 libgfx 的光标图像资源")
    parser.add_argument(
        "--check", action="store_true",
        help="只校验生成物与生成器是否一致（不一致则非零退出）")
    args = parser.parse_args(argv)

    c_source, golden = build_outputs()

    if args.check:
        problems: List[str] = []
        for path, expected in ((OUT_C, c_source), (OUT_GOLDEN, golden)):
            rel = os.path.relpath(path, REPO_ROOT)
            if not os.path.isfile(path):
                problems.append("%s is missing" % rel)
                continue
            issue = diff_text(expected, _read_text(path), rel)
            if issue:
                problems.append(issue)
        if problems:
            sys.stderr.write("cursor icon assets are out of date:\n")
            for problem in problems:
                sys.stderr.write("  %s\n" % problem)
            sys.stderr.write("run: python3 tools/gen_cursor_icon.py\n")
            return 1
        print("cursor icon assets are up to date")
        return 0

    _write_text(OUT_C, c_source)
    _write_text(OUT_GOLDEN, golden)
    print("wrote %s" % os.path.relpath(OUT_C, REPO_ROOT))
    print("wrote %s" % os.path.relpath(OUT_GOLDEN, REPO_ROOT))
    return 0


if __name__ == "__main__":
    sys.exit(main())
