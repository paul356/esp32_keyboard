#!/usr/bin/env python3
# Copyright (C) 2026 panhao356@gmail.com
# SPDX-License-Identifier: GPL-3.0-or-later
"""Generate the Password menu LVGL icons as filled palette-block pictograms.

The five Password menu icons are original project artwork (GPL-3.0-or-later)
drawn in this generator as flat matte palette-block tiles with filled,
rounded-square silhouettes matching the established menu icon family: a full
76x76 rounded-square tile with transparent corners and a flat color-block
backplate (no glossy gradient or sheen), a bold filled semantic glyph with a
thick dark-navy contour, two-to-four flat tonal values, a modest top-left
highlight and a small tight shadow. This is Variant B of the issue #81 style
review, selected as the reversible default until the user confirms a visual
direction (Variant A was the unified midnight-tile alternative).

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
OUTLINE = "#122334"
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

# Variant B matte palette-block tiles, one flat color per Password icon.
# Each tile is a full 76x76 rounded square with transparent corners; there is
# no gradient, sheen or rim so the family matches the existing flat color-block
# menu tiles and keeps contrast under the 30% white focus recolor.
TILE_COLORS = {
    "password_icon": "#35546F",
    "password_add_icon": "#29BAD6",
    "password_list_icon": "#1E3A5C",
    "password_input_icon": "#5FC7AA",
    "password_delete_icon": "#D24A3D",
}

# Semantic glyph palettes: shared dark-navy contour (#122334) with 2-4 flat
# tonal values and a consistent top-left highlight / small tight shadow.
GLYPH_PALETTES = {
    "password_icon": {
        "base": "#F7C13A",
        "hi": "#FFE88A",
        "shade": "#D18A14",
    },
    "password_add_icon": {
        "plus": "#FFFFFF",
        "plus_hi": "#FFFFFF",
        "plus_shade": "#BFE7F5",
    },
    "password_list_icon": {
        "page": "#FCF8EC",
        "header": "#1F7FC4",
        "bar": "#1F7FC4",
        "bar_shade": "#155E98",
    },
    "password_input_icon": {
        "body": "#1E3955",
        "hi": "#31577A",
        "shade": "#12273B",
        "key": "#FFFFFF",
        "key_shade": "#D0ECF8",
        "key_shadow": "#0A1A2A",
        "key_hi": "#FFFFFF",
    },
    "password_delete_icon": {
        "body": "#FFF6F0",
        "hi": "#FFFFFF",
        "shade": "#FFCFC4",
        "rib": "#D24A3D",
    },
}


def _key_glyph():
    pal = GLYPH_PALETTES["password_icon"]
    return f"""<g transform="translate(4.5 1.7) translate(38 38) scale(1.14) translate(-38 -38) rotate(32 38 38)">
  <rect x="48" y="37.5" width="5.8" height="11.8" rx="2" fill="{pal['base']}" stroke="{OUTLINE}" stroke-width="2.7" stroke-linejoin="round"/>
  <rect x="54.6" y="37.5" width="5.8" height="9.2" rx="2" fill="{pal['base']}" stroke="{OUTLINE}" stroke-width="2.7" stroke-linejoin="round"/>
  <rect x="27.5" y="33" width="31" height="10" rx="5" fill="{pal['base']}" stroke="{OUTLINE}" stroke-width="2.8"/>
  <rect x="31" y="35.0" width="22" height="2.4" rx="1.2" fill="{pal['hi']}"/>
  <rect x="31" y="40.0" width="24" height="1.6" rx="0.8" fill="{pal['shade']}"/>
  <circle cx="22" cy="38" r="11.8" fill="{pal['base']}" stroke="{OUTLINE}" stroke-width="2.8"/>
  <circle cx="22" cy="38" r="5.2" fill="{OUTLINE}"/>
  <path d="M14.3 31.4 A9.4 9.4 0 0 1 27.0 28.6" fill="none" stroke="{pal['hi']}" stroke-width="2.5" stroke-linecap="round"/>
  <path d="M29.9 44.5 A9.4 9.4 0 0 1 14.8 45.7" fill="none" stroke="{pal['shade']}" stroke-width="2.0" stroke-linecap="round"/>
</g>"""


def _plus_glyph():
    pal = GLYPH_PALETTES["password_add_icon"]
    return f"""<path d="M30.5 11 H45.5 Q49.5 11 49.5 15 V29 H63.5 Q65 29 65 30.5 V45.5 Q65 47 63.5 47 H49.5 V61 Q49.5 65 45.5 65 H30.5 Q26.5 65 26.5 61 V47 H12.5 Q11 47 11 45.5 V30.5 Q11 29 12.5 29 H26.5 V15 Q26.5 11 30.5 11 Z" fill="{pal['plus']}" stroke="{OUTLINE}" stroke-width="2.8" stroke-linejoin="round"/>
<rect x="28.5" y="14" width="19" height="3.2" rx="1.6" fill="{pal['plus_hi']}"/>
<rect x="14" y="31.2" width="15" height="3.2" rx="1.6" fill="{pal['plus_hi']}"/>
<rect x="47" y="44" width="15" height="2.8" rx="1.4" fill="{pal['plus_shade']}"/>
<rect x="34" y="47" width="3.2" height="15" rx="1.6" fill="{pal['plus_shade']}"/>"""


def _list_glyph():
    pal = GLYPH_PALETTES["password_list_icon"]
    return f"""<path d="M23 10 H53 Q60 10 60 17 V24 H16 V17 Q16 10 23 10 Z" fill="{pal['header']}" stroke="{OUTLINE}" stroke-width="2.8" stroke-linejoin="round"/>
<rect x="16" y="19.5" width="44" height="46.5" rx="7.0" fill="{pal['page']}" stroke="{OUTLINE}" stroke-width="2.8"/>
<rect x="16" y="19.5" width="44" height="5.4" rx="2.7" fill="{pal['header']}"/>
<path d="M20 27 H56" stroke="{pal['header']}" stroke-width="1.7" opacity="0.9"/>
<circle cx="26.6" cy="35.2" r="3.5" fill="{pal['bar']}"/>
<rect x="33.5" y="31.9" width="20.0" height="6.6" rx="3.3" fill="{pal['bar']}"/>
<rect x="33.5" y="33.9" width="20.0" height="1.9" rx="0.95" fill="{pal['bar_shade']}"/>
<circle cx="26.6" cy="47.2" r="3.5" fill="{pal['bar']}"/>
<rect x="33.5" y="43.9" width="20.0" height="6.6" rx="3.3" fill="{pal['bar']}"/>
<rect x="33.5" y="45.9" width="20.0" height="1.9" rx="0.95" fill="{pal['bar_shade']}"/>
<circle cx="26.6" cy="59.2" r="3.5" fill="{pal['bar']}"/>
<rect x="33.5" y="55.9" width="14.0" height="6.6" rx="3.3" fill="{pal['bar']}"/>
<rect x="33.5" y="57.9" width="14.0" height="1.9" rx="0.95" fill="{pal['bar_shade']}"/>"""


def _kb_key(x, y, width, height):
    pal = GLYPH_PALETTES["password_input_icon"]
    return (
        f'<rect x="{x}" y="{y + 1.1:.2f}" width="{width}" height="{height}" '
        f'rx="2.0" fill="{pal["key_shadow"]}"/>'
        f'<rect x="{x}" y="{y}" width="{width}" height="{height}" '
        f'rx="2.0" fill="{pal["key"]}"/>'
        f'<rect x="{x + 0.8:.2f}" y="{y + height - 2.0:.2f}" '
        f'width="{width - 1.6:.2f}" height="1.5" rx="0.75" fill="{pal["key_shade"]}"/>'
    )


def _keyboard_glyph():
    pal = GLYPH_PALETTES["password_input_icon"]
    parts = [
        f'<rect x="10" y="17.5" width="56" height="42" rx="9" '
        f'fill="{pal["body"]}" stroke="{OUTLINE}" stroke-width="2.8"/>',
        f'<rect x="13" y="19.8" width="50" height="3.5" rx="1.75" '
        f'fill="{pal["hi"]}"/>',
        f'<rect x="13" y="53.5" width="50" height="3.6" rx="1.8" '
        f'fill="{pal["shade"]}"/>',
    ]
    for row_y in (24.6, 33.8):
        for index in range(6):
            parts.append(_kb_key(13.4 + index * 8.55, row_y, 6.4, 7.8))
    parts.append(_kb_key(13.4, 43.2, 6.4, 8.2))
    parts.append(_kb_key(22.2, 43.2, 31.6, 8.2))
    parts.append(
        f'<rect x="25.0" y="44.8" width="23" height="1.6" rx="0.8" '
        f'fill="{pal["key_hi"]}"/>'
    )
    parts.append(_kb_key(56.2, 43.2, 6.4, 8.2))
    return "\n".join(parts)


def _trash_glyph():
    pal = GLYPH_PALETTES["password_delete_icon"]
    return f"""<rect x="29.5" y="9.5" width="17" height="12" rx="4.5" fill="{pal['body']}" stroke="{OUTLINE}" stroke-width="2.8"/>
<rect x="33.8" y="12.6" width="8.4" height="5.2" rx="1.8" fill="{OUTLINE}"/>
<path d="M19.6 26.5 H56.4 L53.9 60.8 Q53.5 65.8 48.3 65.8 H27.7 Q22.5 65.8 22.1 60.8 Z" fill="{pal['body']}" stroke="{OUTLINE}" stroke-width="2.8" stroke-linejoin="round"/>
<rect x="14" y="17.5" width="48" height="9.0" rx="4.0" fill="{pal['body']}" stroke="{OUTLINE}" stroke-width="2.8"/>
<rect x="17" y="19.4" width="29" height="2.4" rx="1.2" fill="{pal['hi']}"/>
<rect x="47.5" y="20.0" width="10.5" height="4.2" rx="2.1" fill="{pal['shade']}"/>
<path d="M25.5 31.5 L26.8 58.0 Q27 60.8 29.5 60.8" fill="none" stroke="{pal['hi']}" stroke-width="2.8" stroke-linecap="round"/>
<rect x="31.4" y="33.5" width="3.0" height="24.5" rx="1.5" fill="{pal['rib']}"/>
<rect x="36.5" y="33.5" width="3.0" height="24.5" rx="1.5" fill="{pal['rib']}"/>
<rect x="41.6" y="33.5" width="3.0" height="24.5" rx="1.5" fill="{pal['rib']}"/>
<path d="M49.8 32.0 L48.9 57.5" fill="none" stroke="{pal['shade']}" stroke-width="2.6" stroke-linecap="round"/>"""


GLYPH_SVGS = {
    "password_icon": _key_glyph(),
    "password_add_icon": _plus_glyph(),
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
 * Original filled rounded-tile pictogram (Variant B matte palette-block tile)
 * for the "{menu_entry}" menu item.
 * Project artwork (GPL-3.0-or-later); no third-party icon source.
 * Generated by tools/generate_password_icons.py as a 76x76
 * LV_COLOR_FORMAT_RGB565A8 full-color image: a 11552-byte RGB565 color plane
 * (flat matte palette-block tile, filled glyph and tight shadow) followed by a
 * 5776-byte A8 alpha plane (transparent tile corners and antialiased edges).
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
    red = count(lambda r, g, b: r >= 150 and r - g >= 60 and r - b >= 60)
    azure = count(lambda r, g, b: b >= 150 and b - r >= 65 and g >= 80)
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
        "red_pixels": red,
        "azure_pixels": azure,
        "bright_pixels": white,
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
                mix = 0x4C / 255.0  # LV_OPA_30 white recolor
                red = red * (1.0 - mix) + 255.0 * mix
                green = green * (1.0 - mix) + 255.0 * mix
                blue = blue * (1.0 - mix) + 255.0 * mix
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
