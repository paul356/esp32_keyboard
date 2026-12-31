#!/usr/bin/env python3
# Copyright (C) 2026 panhao356@gmail.com
# SPDX-License-Identifier: GPL-3.0-or-later
"""Generate the Password menu LVGL icons as unified neutral-palette tiles.

The five Password menu icons are original project artwork (GPL-3.0-or-later)
drawn in this generator as flat matte rounded-square pictograms matching the
established menu icon family: every icon shares one full 76x76 midnight-navy
rounded-square tile with transparent corners (radius 9), a thick dark-navy
contour, warm-white/cream glyph fills, one restrained gold accent and a small
tight shadow. The palette is limited to the shared tile, warm white (with its
matte shade), gold (with its matte shade), the contour and the shadow; there
are no per-icon tile hues or decorative surface effects. The Add Password
glyph is a golden key with a small warm-white circular plus badge at the
lower right so it reads as key-plus rather than a standalone cross.

Each icon is emitted as a 76x76 LV_COLOR_FORMAT_RGB565A8 image (17328 bytes:
a 11552-byte little-endian RGB565 color plane followed by a 5776-byte A8
alpha plane). The tile spans the full 76x76 canvas with transparent rounded
corners (corner radius 9 px, matching the existing menu tiles) and the glyph
is centered inside it. The SVG layers are rasterized at 4x supersampling
(304x304), box-downsampled to 76x76, composited with the shared tile and
small tight shadow, and quantized to RGB565A8 deterministically.

This is a development-time tool only. The committed C arrays are the build
artifacts; IDF builds and host tests never invoke this script.

Requirements (dev only): Python 3, PyGObject with Rsvg 2.0 and pycairo.
The SVG sources are embedded below (no network access is needed); each C file
header records the SHA-256 of its embedded SVG layers. See
components/display/icons/ICON_STORAGE.md for the storage audit and style
provenance.
"""

import argparse
import hashlib
import json
import math
import pathlib
import sys

IMAGE_W = 76
IMAGE_H = 76
SUPERSAMPLE = 4
ALPHA_THRESHOLD = 8
RGB565_BYTES = IMAGE_W * IMAGE_H * 2
ALPHA_BYTES = IMAGE_W * IMAGE_H
DATA_SIZE = RGB565_BYTES + ALPHA_BYTES

TILE_RADIUS = 9.0
TILE_COLOR = "#1E3247"
OUTLINE = "#0B1622"
WARM_WHITE = "#F5F0E5"
WARM_WHITE_SHADE = "#D8D0BF"
GOLD = "#F2BE4A"
GOLD_SHADE = "#C98A26"
SHADOW_RGB = (6, 14, 24)
SHADOW_OPACITY = 0.22
SHADOW_OFFSET = (1.2, 1.5)
SHADOW_SIGMA = 0.8

# (C symbol, menu entry) in menu order.
ICONS = (
    ("password_icon", "Passwords"),
    ("password_add_icon", "Add Password"),
    ("password_list_icon", "List Passwords"),
    ("password_input_icon", "Input Password"),
    ("password_delete_icon", "Delete Password"),
)

# One flat midnight-navy tile shared by all five Password icons. Each tile is
# a full 76x76 rounded square with transparent corners.
TILE_COLORS = {symbol: TILE_COLOR for symbol, _menu_entry in ICONS}

# Shared glyph palettes: dark-navy contour plus at most three flat fill tones
# per icon drawn from warm white, warm-white shade, gold and gold shade.
GLYPH_PALETTES = {
    "password_icon": {
        "gold": GOLD,
        "gold_shade": GOLD_SHADE,
    },
    "password_add_icon": {
        "gold": GOLD,
        "gold_shade": GOLD_SHADE,
        "badge": WARM_WHITE,
    },
    "password_list_icon": {
        "page": WARM_WHITE,
        "accent": GOLD,
    },
    "password_input_icon": {
        "body": WARM_WHITE,
        "accent": GOLD,
        "shade": WARM_WHITE_SHADE,
    },
    "password_delete_icon": {
        "body": WARM_WHITE,
        "accent": GOLD,
    },
}


def _key_shape(pal):
    return f"""  <rect x="47.5" y="39.5" width="5.8" height="10.5" rx="1.8" fill="{pal['gold']}" stroke="{OUTLINE}" stroke-width="2.6" stroke-linejoin="round"/>
  <rect x="55.0" y="39.5" width="5.8" height="8.0" rx="1.8" fill="{pal['gold']}" stroke="{OUTLINE}" stroke-width="2.6" stroke-linejoin="round"/>
  <rect x="28" y="33.2" width="32.5" height="9.6" rx="4.8" fill="{pal['gold']}" stroke="{OUTLINE}" stroke-width="2.8"/>
  <rect x="31.5" y="39.2" width="24.5" height="2.2" rx="1.1" fill="{pal['gold_shade']}"/>
  <circle cx="21" cy="38" r="11.4" fill="{pal['gold']}" stroke="{OUTLINE}" stroke-width="2.8"/>
  <circle cx="21" cy="38" r="4.9" fill="{OUTLINE}"/>
  <path d="M15.0 44.2 A8.8 8.8 0 0 0 27.2 44.2" fill="none" stroke="{pal['gold_shade']}" stroke-width="2.2" stroke-linecap="round"/>"""


def _key_glyph():
    pal = GLYPH_PALETTES["password_icon"]
    return f"""<g transform="translate(38 38) scale(0.94) rotate(-34) translate(-38 -38)">
{_key_shape(pal)}
</g>"""


def _add_glyph():
    pal = GLYPH_PALETTES["password_add_icon"]
    return f"""<g transform="translate(38 38) translate(-4 -8) scale(0.76) rotate(-30) translate(-38 -38)">
{_key_shape(pal)}
</g>
<circle cx="53" cy="52" r="12.5" fill="{pal['badge']}" stroke="{OUTLINE}" stroke-width="2.8"/>
<rect x="51.35" y="45.6" width="3.3" height="12.8" rx="1.65" fill="{OUTLINE}"/>
<rect x="46.6" y="50.35" width="12.8" height="3.3" rx="1.65" fill="{OUTLINE}"/>"""


def _list_glyph():
    pal = GLYPH_PALETTES["password_list_icon"]
    parts = [
        f'<rect x="20" y="11" width="36" height="51" rx="7" '
        f'fill="{pal["page"]}" stroke="{OUTLINE}" stroke-width="2.8"/>',
        f'<path d="M27 11 H49 Q56 11 56 18 V24 H20 V18 Q20 11 27 11 Z" '
        f'fill="{pal["accent"]}" stroke="{OUTLINE}" stroke-width="2.8" '
        f'stroke-linejoin="round"/>',
    ]
    for row_y, bar_width in ((32.5, 14.5), (43.5, 14.5), (54.5, 10.5)):
        parts.append(
            f'<circle cx="28" cy="{row_y}" r="2.8" fill="{pal["accent"]}" '
            f'stroke="{OUTLINE}" stroke-width="1.3"/>'
        )
        parts.append(
            f'<rect x="34.5" y="{row_y - 2.7:.1f}" width="{bar_width}" height="5.4" '
            f'rx="2.7" fill="{OUTLINE}"/>'
        )
    return "\n".join(parts)


def _keyboard_glyph():
    pal = GLYPH_PALETTES["password_input_icon"]
    parts = [
        f'<rect x="9" y="16.5" width="58" height="43" rx="9" '
        f'fill="{pal["body"]}" stroke="{OUTLINE}" stroke-width="2.8"/>',
        f'<rect x="13" y="54.4" width="50" height="2.2" rx="1.1" '
        f'fill="{pal["shade"]}"/>',
    ]
    for row_y in (23.5, 32.7, 41.9):
        row_height = 8.2 if row_y > 40 else 7.2
        if row_y > 40:
            positions = (13.0, 21.68, 56.4)
            widths = (6.6, 32.64, 6.6)
        else:
            positions = tuple(13.0 + index * 8.68 for index in range(6))
            widths = (6.6,) * 6
        for x_pos, width in zip(positions, widths):
            if row_y > 40 and 20 < x_pos < 30:
                parts.append(
                    f'<rect x="{x_pos:.2f}" y="{row_y}" width="{width:.2f}" '
                    f'height="{row_height}" rx="2.0" fill="{pal["accent"]}" '
                    f'stroke="{OUTLINE}" stroke-width="1.4"/>'
                )
            else:
                parts.append(
                    f'<rect x="{x_pos:.2f}" y="{row_y}" width="{width}" '
                    f'height="{row_height}" rx="1.8" fill="{OUTLINE}"/>'
                )
    return "\n".join(parts)


def _trash_glyph():
    pal = GLYPH_PALETTES["password_delete_icon"]
    return f"""<rect x="29.5" y="10" width="17" height="13" rx="4.5" fill="{pal['accent']}" stroke="{OUTLINE}" stroke-width="2.8"/>
<path d="M21.5 28.5 H54.5 L52.2 60.8 Q51.8 65.2 47.4 65.2 H28.6 Q24.2 65.2 23.8 60.8 Z" fill="{pal['body']}" stroke="{OUTLINE}" stroke-width="2.8" stroke-linejoin="round"/>
<rect x="14.5" y="19.5" width="47" height="9.6" rx="4.2" fill="{pal['accent']}" stroke="{OUTLINE}" stroke-width="2.8"/>
<rect x="31.0" y="34.5" width="3.2" height="23" rx="1.6" fill="{pal['accent']}"/>
<rect x="36.4" y="34.5" width="3.2" height="23" rx="1.6" fill="{pal['accent']}"/>
<rect x="41.8" y="34.5" width="3.2" height="23" rx="1.6" fill="{pal['accent']}"/>"""


GLYPH_SVGS = {
    "password_icon": _key_glyph(),
    "password_add_icon": _add_glyph(),
    "password_list_icon": _list_glyph(),
    "password_input_icon": _keyboard_glyph(),
    "password_delete_icon": _trash_glyph(),
}

TILE_SVGS = {
    symbol: f"""<svg xmlns="http://www.w3.org/2000/svg" width="76" height="76" viewBox="0 0 76 76">
  <rect x="0" y="0" width="76" height="76" rx="{TILE_RADIUS:g}" fill="{color}"/>
</svg>"""
    for symbol, color in TILE_COLORS.items()
}

C_HEADER = """/*
 * Copyright (C) 2026 panhao356@gmail.com
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Original flat matte rounded-tile pictogram (issue #83 neutral palette
 * redesign) for the "{menu_entry}" menu item.
 * Project artwork (GPL-3.0-or-later); no third-party icon source.
 * Generated by tools/generate_password_icons.py as a 76x76
 * LV_COLOR_FORMAT_RGB565A8 full-color image: a 11552-byte RGB565 color plane
 * (unified midnight-navy tile, warm-white/gold glyph and tight shadow)
 * followed by a 5776-byte A8 alpha plane (transparent tile corners and
 * antialiased edges).
 * Embedded SVG SHA-256: {svg_sha256}
 */
#ifdef __has_include
    #if __has_include("lvgl.h")
        #ifndef LV_LVGL_H_INCLUDE_SIMPLE
            #define LV_LVGL_H_INCLUDE_SIMPLE
        #endif
    #endif
#endif

#if defined(LV_LVGL_H_INCLUDE_SIMPLE)
    #include "lvgl.h"
#else
    #include "lvgl/lvgl.h"
#endif


#ifndef LV_ATTRIBUTE_MEM_ALIGN
#define LV_ATTRIBUTE_MEM_ALIGN
#endif

#ifndef LV_ATTRIBUTE_IMAGE_{upper_symbol}
#define LV_ATTRIBUTE_IMAGE_{upper_symbol}
#endif

const LV_ATTRIBUTE_MEM_ALIGN LV_ATTRIBUTE_LARGE_CONST LV_ATTRIBUTE_IMAGE_{upper_symbol} uint8_t {symbol}_map[] = {{
"""

C_FOOTER = """}};

const lv_image_dsc_t {symbol} = {{
  .header.cf = LV_COLOR_FORMAT_RGB565A8,
  .header.magic = LV_IMAGE_HEADER_MAGIC,
  .header.w = {width},
  .header.h = {height},
  .data_size = {data_size},
  .data = {symbol}_map,
}};
"""


def sha256_bytes(data):
    return hashlib.sha256(data).hexdigest()


def tile_svg(symbol):
    return TILE_SVGS[symbol]


def glyph_svg(symbol):
    return f"""<svg xmlns="http://www.w3.org/2000/svg" width="76" height="76" viewBox="0 0 76 76">
{GLYPH_SVGS[symbol]}
</svg>"""


def svg_sha256(symbol):
    layers = TILE_SVGS[symbol].encode("utf-8") + b"\n" + glyph_svg(symbol).encode("utf-8")
    return sha256_bytes(layers)


def _render_svg_rgba(svg_text, size=IMAGE_W, supersample=SUPERSAMPLE):
    """Rasterize an SVG at 4x and box-downsample to size x size straight RGBA."""
    import cairo
    import gi

    gi.require_version("Rsvg", "2.0")
    from gi.repository import Rsvg

    side = size * supersample
    surface = cairo.ImageSurface(cairo.FORMAT_ARGB32, side, side)
    context = cairo.Context(surface)
    context.set_source_rgba(0, 0, 0, 0)
    context.paint()
    handle = Rsvg.Handle.new_from_data(svg_text.encode("utf-8"))
    viewport = Rsvg.Rectangle()
    viewport.x = 0
    viewport.y = 0
    viewport.width = side
    viewport.height = side
    handle.render_document(context, viewport)
    surface.flush()
    pixels = bytes(surface.get_data())
    stride = surface.get_stride()

    result = []
    samples = supersample * supersample
    for y in range(size):
        for x in range(size):
            total_b = total_g = total_r = total_a = 0
            for sy in range(supersample):
                row = (y * supersample + sy) * stride
                for sx in range(supersample):
                    offset = row + (x * supersample + sx) * 4
                    total_b += pixels[offset]
                    total_g += pixels[offset + 1]
                    total_r += pixels[offset + 2]
                    total_a += pixels[offset + 3]
            if total_a:
                scale = 255.0 / total_a
                red = min(255.0, total_r * scale)
                green = min(255.0, total_g * scale)
                blue = min(255.0, total_b * scale)
                alpha = total_a / samples
            else:
                red = green = blue = alpha = 0.0
            result.append((red, green, blue, alpha))
    return result


def _blur_alpha(alpha, sigma=SHADOW_SIGMA, radius=2):
    table = []
    for dy in range(-radius, radius + 1):
        for dx in range(-radius, radius + 1):
            weight = math.exp(-(dx * dx + dy * dy) / (2.0 * sigma * sigma))
            table.append((dx, dy, weight))
    total = sum(weight for _, _, weight in table)
    size = IMAGE_W
    blurred = [0.0] * (size * size)
    for y in range(size):
        for x in range(size):
            value = 0.0
            for dx, dy, weight in table:
                xx = x - dx
                yy = y - dy
                if 0 <= xx < size and 0 <= yy < size:
                    value += alpha[yy * size + xx] * weight
            blurred[y * size + x] = value / total
    return blurred


def _composite_pixels(symbol):
    """Compose tile + blurred glyph shadow + glyph into 76x76 RGBA pixels."""
    tile = _render_svg_rgba(tile_svg(symbol))
    glyph = _render_svg_rgba(glyph_svg(symbol))
    shadow_alpha = _blur_alpha([pixel[3] for pixel in glyph])
    dx, dy = SHADOW_OFFSET
    shadow_r, shadow_g, shadow_b = SHADOW_RGB
    composed = []
    for y in range(IMAGE_H):
        for x in range(IMAGE_W):
            red, green, blue, alpha = tile[y * IMAGE_W + x]
            source_x = x - dx
            source_y = y - dy
            shadow = 0.0
            if 0 <= source_x < IMAGE_W and 0 <= source_y < IMAGE_H:
                ix = int(round(source_x))
                iy = int(round(source_y))
                if 0 <= ix < IMAGE_W and 0 <= iy < IMAGE_H:
                    shadow = (
                        (shadow_alpha[iy * IMAGE_W + ix] / 255.0)
                        * SHADOW_OPACITY
                        * (alpha / 255.0)
                    )
            if shadow > 0.0:
                red = red * (1.0 - shadow) + shadow_r * shadow
                green = green * (1.0 - shadow) + shadow_g * shadow
                blue = blue * (1.0 - shadow) + shadow_b * shadow
            glyph_red, glyph_green, glyph_blue, glyph_alpha = glyph[y * IMAGE_W + x]
            if glyph_alpha > 0.0:
                amount = (glyph_alpha / 255.0) * (alpha / 255.0)
                red = red * (1.0 - amount) + glyph_red * amount
                green = green * (1.0 - amount) + glyph_green * amount
                blue = blue * (1.0 - amount) + glyph_blue * amount
            final_alpha = alpha if alpha >= ALPHA_THRESHOLD else 0.0
            composed.append((red, green, blue, final_alpha))
    return composed


def rgb565_pack(red, green, blue):
    red = max(0, min(255, int(red + 0.5)))
    green = max(0, min(255, int(green + 0.5)))
    blue = max(0, min(255, int(blue + 0.5)))
    r5 = (red * 31 + 127) // 255
    g6 = (green * 63 + 127) // 255
    b5 = (blue * 31 + 127) // 255
    return (r5 << 11) | (g6 << 5) | b5


def decode_rgb565(value):
    r5 = (value >> 11) & 0x1F
    g6 = (value >> 5) & 0x3F
    b5 = value & 0x1F
    return ((r5 << 3) | (r5 >> 2), (g6 << 2) | (g6 >> 4), (b5 << 3) | (b5 >> 2))


def build_image_bytes(symbol):
    """Return RGB565A8 bytes: color plane then alpha plane, 76x76 canvas."""
    composed = _composite_pixels(symbol)
    color_plane = bytearray(RGB565_BYTES)
    alpha_plane = bytearray(ALPHA_BYTES)
    for index, (red, green, blue, alpha) in enumerate(composed):
        value_alpha = max(0, min(255, int(alpha + 0.5)))
        if value_alpha < ALPHA_THRESHOLD:
            value_alpha = 0
        alpha_plane[index] = value_alpha
        if value_alpha == 0:
            continue
        value = rgb565_pack(red, green, blue)
        color_plane[2 * index] = value & 0xFF
        color_plane[2 * index + 1] = value >> 8
    return bytes(color_plane + alpha_plane)


def decode_rgb565a8(image_bytes):
    count = IMAGE_W * IMAGE_H
    pixels = []
    for index in range(count):
        value = image_bytes[2 * index] | (image_bytes[2 * index + 1] << 8)
        red, green, blue = decode_rgb565(value)
        pixels.append((red, green, blue, image_bytes[RGB565_BYTES + index]))
    return pixels


def _hex_rgb(color):
    color = color.lstrip("#")
    return tuple(int(color[index:index + 2], 16) for index in (0, 2, 4))


def collect_stats(symbol, image_bytes):
    pixels = decode_rgb565a8(image_bytes)
    glyph = [pixel for pixel in pixels if pixel[3] > 0]
    colors = {(red, green, blue) for red, green, blue, _alpha in glyph}
    non_gray = {color for color in colors if max(color) - min(color) >= 12}
    luminances = [
        0.2126 * red + 0.7152 * green + 0.0722 * blue
        for red, green, blue in colors
    ]

    def count(predicate):
        return sum(1 for pixel in glyph if predicate(*pixel[:3]))

    dark_outline = count(lambda r, g, b: max(r, g, b) <= 100)
    gold = count(
        lambda r, g, b: r >= 170 and g >= 110 and r - g >= 15
        and g - b >= 35 and b <= 170
    )
    warm_white = count(lambda r, g, b: min(r, g, b) >= 200 and r >= g >= b)
    white = count(lambda r, g, b: min(r, g, b) >= 225)
    corners = [
        pixels[0][3],
        pixels[IMAGE_W - 1][3],
        pixels[(IMAGE_H - 1) * IMAGE_W][3],
        pixels[-1][3],
    ]
    return {
        "symbol": symbol,
        "bytes": len(image_bytes),
        "format": "RGB565A8",
        "width": IMAGE_W,
        "height": IMAGE_H,
        "rgb565_bytes": RGB565_BYTES,
        "alpha_bytes": ALPHA_BYTES,
        "svg_sha256": svg_sha256(symbol),
        "nonzero_alpha_pixels": len(glyph),
        "opaque_alpha_pixels": sum(1 for pixel in pixels if pixel[3] == 255),
        "alpha_coverage": round(len(glyph) / len(pixels), 6),
        "corner_alpha": corners,
        "unique_rgb_colors": len(colors),
        "non_gray_colors": len(non_gray),
        "luminance_min": round(min(luminances), 2),
        "luminance_max": round(max(luminances), 2),
        "luminance_range": round(max(luminances) - min(luminances), 2),
        "dark_outline_pixels": dark_outline,
        "gold_pixels": gold,
        "warm_white_pixels": warm_white,
        "bright_pixels": white,
        "tile_rgb": list(decode_rgb565(rgb565_pack(*_hex_rgb(TILE_COLOR)))),
        "mean_rgb": [
            round(sum(pixel[channel] for pixel in glyph) / len(glyph), 2)
            for channel in range(3)
        ],
    }


def format_c_file(symbol, menu_entry, image_bytes):
    rows = []
    for offset in range(0, len(image_bytes), IMAGE_W):
        row = image_bytes[offset : offset + IMAGE_W]
        rows.append("  " + ", ".join(f"0x{byte:02x}" for byte in row) + ",")

    return (
        C_HEADER.format(
            menu_entry=menu_entry,
            svg_sha256=svg_sha256(symbol),
            upper_symbol=symbol.upper(),
            symbol=symbol,
        )
        + "\n".join(rows)
        + "\n"
        + C_FOOTER.format(
            symbol=symbol,
            width=IMAGE_W,
            height=IMAGE_H,
            data_size=DATA_SIZE,
        )
    )


def _lvgl_recolor565(value):
    """Exact lv_draw_sw_img.c RGB565 white recolor at LV_OPA_30 (76)."""
    mix = 0x4C
    mix_inv = 255 - mix
    r5 = (value >> 11) & 0x1F
    g6 = (value >> 5) & 0x3F
    b5 = value & 0x1F
    out_r = ((31 * mix + r5 * mix_inv) << 3) & 0xF800
    out_g = ((63 * mix + g6 * mix_inv) >> 3) & 0x07E0
    out_b = (31 * mix + b5 * mix_inv) >> 8
    return out_r | out_g | out_b


def _draw_display_icon(context, pixels, origin_x, origin_y, background, focused):
    """Draw a 76x76 icon scaled to the 72x72 menu widget with focus styling."""
    import cairo

    widget = 72
    scale = widget / IMAGE_W
    if focused:
        context.set_source_rgb(0x40 / 255.0, 0x40 / 255.0, 0x40 / 255.0)
        context.rectangle(origin_x, origin_y, widget, widget)
        context.fill()
        context.set_source_rgb(1, 1, 1)
        context.set_line_width(1)
        context.rectangle(origin_x + 0.5, origin_y + 0.5, widget - 1, widget - 1)
        context.stroke()
    else:
        context.set_source_rgb(0x20 / 255.0, 0x20 / 255.0, 0x20 / 255.0)
        context.rectangle(origin_x, origin_y, widget, widget)
        context.fill()
    # Box-downsample the 76x76 source into the 72x72 widget rectangle.
    for wy in range(widget):
        sy0 = wy * IMAGE_W / widget
        sy1 = (wy + 1) * IMAGE_W / widget
        for wx in range(widget):
            sx0 = wx * IMAGE_W / widget
            sx1 = (wx + 1) * IMAGE_W / widget
            total_r = total_g = total_b = total_a = 0.0
            weight_sum = 0.0
            for sy in range(int(math.floor(sy0)), min(IMAGE_H, int(math.ceil(sy1)))):
                y_overlap = min(sy + 1, sy1) - max(sy, sy0)
                if y_overlap <= 0:
                    continue
                for sx in range(int(math.floor(sx0)), min(IMAGE_W, int(math.ceil(sx1)))):
                    x_overlap = min(sx + 1, sx1) - max(sx, sx0)
                    if x_overlap <= 0:
                        continue
                    weight = x_overlap * y_overlap
                    red, green, blue, alpha = pixels[sy * IMAGE_W + sx]
                    amount = (alpha / 255.0) * weight
                    total_r += red * amount
                    total_g += green * amount
                    total_b += blue * amount
                    total_a += amount
                    weight_sum += weight
            alpha = total_a / weight_sum if weight_sum else 0.0
            if alpha <= 0.0:
                continue
            red = total_r / total_a
            green = total_g / total_a
            blue = total_b / total_a
            if focused:
                packed = rgb565_pack(red, green, blue)
                red, green, blue = decode_rgb565(_lvgl_recolor565(packed))
            if focused:
                bg_r = bg_g = bg_b = 0x40 / 255.0
            else:
                bg_r = bg_g = bg_b = 0x20 / 255.0
            out_r = bg_r * (1.0 - alpha) + (red / 255.0) * alpha
            out_g = bg_g * (1.0 - alpha) + (green / 255.0) * alpha
            out_b = bg_b * (1.0 - alpha) + (blue / 255.0) * alpha
            context.set_source_rgb(out_r, out_g, out_b)
            context.rectangle(origin_x + wx, origin_y + wy, 1, 1)
            context.fill()


def write_previews(icons, preview_dir):
    import cairo

    preview_dir = pathlib.Path(preview_dir)
    preview_dir.mkdir(parents=True, exist_ok=True)
    widget = 72
    gap = 10
    margin = 10
    width = margin * 2 + len(icons) * widget + (len(icons) - 1) * gap
    height = margin * 2 + widget
    for name, focused, background in (
        ("unfocused", False, 0x202020),
        ("focused", True, 0x404040),
    ):
        surface = cairo.ImageSurface(cairo.FORMAT_RGB24, width, height)
        context = cairo.Context(surface)
        context.set_source_rgb(
            ((background >> 16) & 0xFF) / 255.0,
            ((background >> 8) & 0xFF) / 255.0,
            (background & 0xFF) / 255.0,
        )
        context.paint()
        for index, (symbol, image_bytes) in enumerate(icons):
            origin_x = margin + index * (widget + gap)
            _draw_display_icon(
                context,
                decode_rgb565a8(image_bytes),
                origin_x,
                margin,
                background,
                focused,
            )
        surface.write_to_png(
            str(preview_dir / f"password-icons-preview-{name}.png")
        )
    stats = [collect_stats(symbol, image_bytes) for symbol, image_bytes in icons]
    (preview_dir / "stats.json").write_text(
        json.dumps(stats, indent=2) + "\n", encoding="utf-8"
    )
    return stats


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--output-dir",
        default=str(
            pathlib.Path(__file__).resolve().parent.parent
            / "components"
            / "display"
            / "icons"
        ),
        help="directory for generated password_*_icon.c files",
    )
    parser.add_argument(
        "--preview-dir",
        help="optional scratch directory for composite preview PNGs and stats",
    )
    args = parser.parse_args()

    output_dir = pathlib.Path(args.output_dir)
    output_dir.mkdir(parents=True, exist_ok=True)
    generated = []
    for symbol, menu_entry in ICONS:
        image_bytes = build_image_bytes(symbol)
        output = output_dir / f"{symbol}.c"
        output.write_text(
            format_c_file(symbol, menu_entry, image_bytes),
            encoding="utf-8",
        )
        print(
            f"wrote {output} ({len(image_bytes)} bytes, "
            f"RGB565A8 {IMAGE_W}x{IMAGE_H}, svg sha256 {svg_sha256(symbol)})"
        )
        generated.append((symbol, image_bytes))

    if args.preview_dir:
        stats = write_previews(generated, args.preview_dir)
        for entry in stats:
            print(
                f"{entry['symbol']}: unique_rgb={entry['unique_rgb_colors']} "
                f"non_gray={entry['non_gray_colors']} "
                f"alpha_pixels={entry['nonzero_alpha_pixels']} "
                f"luminance={entry['luminance_min']}..{entry['luminance_max']}"
            )
        print(f"wrote previews and stats to {args.preview_dir}")

    return 0


if __name__ == "__main__":
    sys.exit(main())
