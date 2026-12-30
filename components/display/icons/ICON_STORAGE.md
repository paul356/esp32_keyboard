# Display icon storage

The display icons are LVGL 9 image descriptors backed by const C arrays. The
five Password menu icons are original project matte palette-block rounded-tile
pictograms (Variant B, GPL-3.0-or-later); the remaining icons are the existing
project assets. This note records the storage audit, style and conversion
rules.

Issue #76 compressed the monochrome display icons to A8 masks and temporarily
replaced the five Password menu icons with A8 masks to fit the then-current
0x1f0000 (2 MB) application partition; the inventory and conversion notes
below record those changes. Issue #77 enabled 8 MB flash and expanded both OTA
app slots to 0x3f0000. Issue #79 used that headroom to restore full-color
RGB565A8 rendering for the five Password menu icons only, keeping the issue
#76 A8 compressions for `bluetooth_target`, `bluetooth_on` and `plug_on` and
keeping every other icon unchanged. Issue #81 restyled only the five Password
icons as matte palette-block rounded-tile pictograms matching the existing
menu icon family; their dimensions, RGB565A8 format and 17328-byte size are
unchanged. Variant B is the reversible default selected after preview review
pending user confirmation; Variant A (unified midnight/navy tile) was the
alternative direction and can be substituted by regenerating the five icons.

## Supported formats

### A8 alpha masks

The firmware builds LVGL 9 with `CONFIG_LV_DRAW_SW_SUPPORT_A8=y`,
`CONFIG_LV_DRAW_SW_SUPPORT_RGB565A8=y` and `CONFIG_LV_USE_IMAGE=y`.
`LV_COLOR_FORMAT_A8` stores one 8-bit coverage byte per pixel (`w * h` bytes)
and is decoded directly from the const array without an RGB color plane. The
image descriptor leaves `header.stride` omitted (zero), which LVGL's legacy
variable-image path converts to `w` bytes per row for A8. A8 masks take their
draw color from the `image_recolor` style property (not only
`image_recolor_opa`), so every A8 consumer in the display component sets
`image_recolor` to white unconditionally:
`keyboard_gui_nonleaf_menu.c` (`create_menu_icon`) and
`keyboard_gui_keyboard_info.c` (`ble_status_img`, `power_status_img`).
Only the three monochrome conversions use A8: `bluetooth_target` (76x76, 5776
bytes), `bluetooth_on` (45x45, 2025 bytes) and `plug_on` (45x45, 2025 bytes).

### RGB565A8 full-color icons

`LV_COLOR_FORMAT_RGB565A8` is a 76x76 full-color image of 17328 bytes:
- a 11552-byte little-endian RGB565 color plane (`76 * 76 * 2` bytes, row-major,
  low byte first), followed by
- a 5776-byte A8 alpha plane (`76 * 76` bytes, one coverage byte per pixel).

The descriptor leaves `header.stride` omitted; LVGL derives the RGB565 row
stride (152 bytes) and places the alpha plane at offset 11552 with a 76-byte
row stride. Transparent pixels carry RGB565 `0x0000` and alpha `0x00`; the
glyph pixels carry multi-tone RGB565 colors and antialiased alpha coverage.
`create_menu_icon` still sets `image_recolor` to white unconditionally, but
LVGL 9 ignores `image_recolor` for RGB565A8 while `image_recolor_opa` is
transparent (the unfocused default), so full color is preserved. In the
focused state the existing `image_recolor_opa = LV_OPA_30` applies a 30% white
highlight over the color plane together with the 0x404040 container and 1 px
white border. A8 masks keep their white glyph behavior. In addition to the
five Password icons, the existing `bluetooth_pc_pair_icon`,
`keyboard_lock_icon`, `keyboard_logging_icon`, `keyboard_meter_icon`,
`keyboard_reset_meter_icon`, `led_pattern_icon` and `switch_icon` keep their
pre-existing RGB565A8 format.

## Inventory

The current inventory below is issue #81. All icon formats and byte sizes are
unchanged from issue #79/#80; issue #81 only replaces the pixel content and
provenance of the five Password icons (still RGB565A8, 76x76, 17328 bytes
each). Every other file is unchanged from issue #76. `Linked` means the map
is present in the baseline `esp32_keyboard.elf`; unlinked files are kept
intact because they are still declared in `menu_icons.h` and are referenced
by commented-out menu entries.

| File | Symbol | Current format, dims, bytes | Delta vs #76 | Linked / consumer |
| --- | --- | --- | ---: | --- |
| `advanced_icon.c` | `advanced_icon` | RGB565, 76x76, 11552 | 0 | Unlinked (commented-out menu entry) |
| `battery_charge.c` | `battery_charge` | RGB565, 45x45, 4050 | 0 | Keyboard info power status |
| `battery_normal.c` | `battery_normal` | RGB565, 45x45, 4050 | 0 | Keyboard info power status |
| `bluetooth_icon.c` | `bluetooth_icon` | RGB565, 76x76, 11552 | 0 | Menu Bluetooth; Bluetooth toggle screen |
| `bluetooth_off.c` | `bluetooth_off` | RGB565, 45x45, 4050 | 0 | Keyboard info BLE status |
| `bluetooth_on.c` | `bluetooth_on` | A8, 45x45, 2025 | 0 | Keyboard info BLE status; white `image_recolor` |
| `bluetooth_pc_pair_icon.c` | `bluetooth_pc_pair` | RGB565A8, 76x76, 17328 | 0 | Menu Pair Keyboard; Bluetooth pairing screen |
| `bluetooth_target.c` | `bluetooth_target` | A8, 76x76, 5776 | 0 | Menu Report Target; white `image_recolor` |
| `games_icon.c` | `games_icon` | RGB565, 76x76, 11552 | 0 | Menu Games |
| `info_icon.c` | `info_icon` | RGB565, 76x76, 11552 | 0 | Menu About |
| `keyboard_icon.c` | `keyboard_icon` | RGB565, 76x76, 11552 | 0 | Menu Keyboard Mode |
| `keyboard_lock_icon.c` | `keyboard_lock_icon` | RGB565A8, 76x76, 17328 | 0 | Unlinked (commented-out menu entry) |
| `keyboard_logging_icon.c` | `keyboard_logging_icon` | RGB565A8, 76x76, 17328 | 0 | Unlinked (commented-out menu entry) |
| `keyboard_meter_icon.c` | `keyboard_meter_icon` | RGB565A8, 76x76, 17328 | 0 | Keyboard Meter screen |
| `keyboard_reset_meter_banner.c` | `keyboard_reset_meter_banner` | RGB565, 228x76, 34656 | 0 | Reset Meter banner |
| `keyboard_reset_meter_icon.c` | `keyboard_meter_reset_icon` | RGB565A8, 76x76, 17328 | 0 | Menu Reset Meter |
| `led_icon.c` | `led_icon` | RGB565, 76x76, 11552 | 0 | Menu LED |
| `led_pattern_icon.c` | `led_pattern_icon` | RGB565A8, 76x76, 17328 | 0 | Menu LED Pattern |
| `lower_case_letter.c` | `lower_case_letter` | RGB565, 45x45, 4050 | 0 | Keyboard info caps status |
| `password_add_icon.c` | `password_add_icon` | RGB565A8, 76x76, 17328 | **+11552** | Menu Add Password; custom matte palette-block tile, azure plus |
| `password_delete_icon.c` | `password_delete_icon` | RGB565A8, 76x76, 17328 | **+11552** | Menu Delete Password; custom matte palette-block tile, coral trash can |
| `password_icon.c` | `password_icon` | RGB565A8, 76x76, 17328 | **+11552** | Menu Passwords; custom matte palette-block tile, golden key |
| `password_input_icon.c` | `password_input_icon` | RGB565A8, 76x76, 17328 | **+11552** | Menu Input Password; custom matte palette-block tile, mint keyboard |
| `password_list_icon.c` | `password_list_icon` | RGB565A8, 76x76, 17328 | **+11552** | Menu List Passwords; custom matte palette-block tile, navy list |
| `plug_on.c` | `plug_on` | A8, 45x45, 2025 | 0 | Keyboard info power status; white `image_recolor` |
| `snake_icon.c` | `snake_icon` | RGB565, 76x76, 11552 | 0 | Menu Snake |
| `switch_icon.c` | `switch_icon` | RGB565A8, 76x76, 17328 | 0 | Menu Toggle Bluetooth/WiFi/LED; toggle screens |
| `upper_case_letter.c` | `upper_case_letter` | RGB565, 45x45, 4050 | 0 | Keyboard info caps status |
| `wifi_icon.c` | `wifi_icon` | RGB565, 76x76, 11552 | 0 | Menu WiFi; WiFi toggle screen |
| `wifi_off.c` | `wifi_off` | RGB565, 45x45, 4050 | 0 | Keyboard info WiFi status |
| `wifi_on.c` | `wifi_on` | RGB565, 45x45, 4050 | 0 | Keyboard info WiFi status |
| `wifi_setting_icon.c` | `wifi_setting_icon` | RGB565, 76x76, 11552 | 0 | Menu WiFi Settings |

All 32 `.c` icon files: **326,976 -> 384,736 bytes (+57,760 bytes)** compared
with issue #76 (`+11,552` bytes for each of the five Password icons). Linked
firmware icon payload: **280,768 -> 338,528 bytes (+57,760 bytes)**; the three
unlinked files account for 46,208 unchanged bytes not present in the ELF. All
five Password icons are linked from the Password menu entries in
`menu_state_machine.c`; no text fallback is used.

Firmware application binary after issue #81: **2,088,608 bytes (0x1fdea0)**
against the expanded `0x3f0000` (4,128,768-byte) `ota_0`/`ota_1` slots, with
**2,040,160 bytes (0x1f2160, 49%) free**. Issue #77's base binary was 2,030,848
bytes (0x1efd00, 2,097,920 bytes free); the restored Password icon payload
consumes 57,760 bytes of that headroom. Issue #81 changes only icon pixel
content/provenance, so the linked icon payload size is unchanged. The ELF
contains all five `password_*_icon` descriptors and their 17328-byte
`password_*_icon_map` arrays (each `0x43b0` bytes).

## Password matte palette-block icons (Variant B)

`tools/generate_password_icons.py` draws the five Password icons as original
filled color SVG layers embedded in the generator (project
GPL-3.0-or-later). The Variant B design matches the existing menu icon
family:

- **Shared rounded-square tile/backplate**: a full 76x76 tile with corner radius 9 px
  and transparent rounded corners (matching the rounded-square
  tile footprint of `games_icon`, `info_icon`, `keyboard_icon`, `wifi_icon`
  and `switch_icon`, and the measured `switch_icon` corner profile). Each tile
  is a single flat matte color block (`#35546F` slate, `#29BAD6` azure,
  `#1E3A5C` navy, `#5FC7AA` mint, `#D24A3D` coral) with no gradient, sheen,
  rim or glossy bevel. At the 72x72 menu widget size the image scales 76 ->
  72 and keeps its full-tile optical footprint.
- **Shared contour and lighting**: every glyph has a thick dark-navy contour
  (`#122334`, 2.7-2.8 px stroke), the same top-left light direction, flat
  highlight/shade accents and a small tight shadow (blurred glyph alpha,
  5x5 Gaussian with sigma 0.8 px, offset 1.2 px right / 1.5 px down, 22% dark
  navy). Every glyph uses 2-4 flat tonal values plus highlight/shadow accents
  and is centered with consistent padding inside the tile.
- **Coherent semantic palette**: the shared radius, contour, lighting and
  palette discipline unify the set; each tile/glyph stays semantically colored
  rather than repeating one flat hue:

| Icon | Tile | Shape / semantic look | Glyph palette roles | Embedded SVG SHA-256 |
| --- | --- | --- | --- | --- |
| `password_icon` | `#35546F` slate | golden diagonal key (round bow, shaft, two teeth) | `#F7C13A`/`#FFE88A`/`#D18A14` gold, `#122334` contour | `ba3df8d15063f910c9b4b7e449750edaf360c30ed348bfb9e546d04bc0f7cbd5` |
| `password_add_icon` | `#29BAD6` azure | chunky white add plus with navy contour | `#FFFFFF` plus, `#BFE7F5` shade, `#122334` contour | `03b15847c0fd78763d7d9d2f2531098f13b6c59e712471cebfaef138c2f87505` |
| `password_list_icon` | `#1E3A5C` navy | cream list sheet with three blue bullet rows | `#FCF8EC` page, `#1F7FC4` header/bars, `#155E98` shade, `#122334` contour | `8963bc859f6cbfd88a1ed23d844e67c45c0b16dc34cac14831a3ef22e36351a5` |
| `password_input_icon` | `#5FC7AA` mint | dark-navy keyboard with white keys and spacebar | `#1E3955`/`#31577A`/`#12273B` body, `#FFFFFF`/`#D0ECF8` keys, `#122334` contour | `3e6a0266b19178e06916f610a5373cf47313e100a9a57cf777d5567f2b9c3837` |
| `password_delete_icon` | `#D24A3D` coral | cream/white trash can with lid, handle and coral ribs | `#FFF6F0`/`#FFFFFF`/`#FFCFC4` body, `#D24A3D` ribs, `#122334` contour | `bf221484089978f918fef312ad2c00cf4b2b5c5d3300907bfeb69e3ce4f7c5a2` |

At 72x72 all five remain high-contrast with flat-tile multi-tone luminance
ranges (about 197-222 levels in the source plane), 66-185 unique colors, a
dark contour count of 476-710 pixels (plus dark navy tiles where applicable),
and glyph bounding boxes 50-60 px wide/tall centered in the tile. On the
focused menu the existing `LV_OPA_30` white recolor lightens the color plane
by 30%; measured 72x72 focus retention keeps 98-102% of the luminance range
and 46-66% of mean saturation, comparable to the existing menu icons, so the
gold key, white plus, cream/blue list, dark-navy/white keyboard and
cream/coral trash remain legible and colorful.

## Rendering pipeline and provenance

`tools/generate_password_icons.py` is a dev-only deterministic tool (not a
firmware or host-test dependency). Requirements: Python 3, PyGObject with
Rsvg 2.0 and pycairo.

1. The tile and glyph SVG layers are embedded in the script (no network
   access, no third-party icon source) and rasterized with librsvg/cairo at
   4x supersampling (304x304) on a transparent ARGB32 surface, then box
   downsampled to 76x76 straight RGBA.
2. A small tight shadow is computed from the glyph alpha with a 5x5 Gaussian
   kernel (sigma 0.8 px), offset (1.2, 1.5) px and blended over the tile at
   22% opacity, clipped by the tile alpha so the rounded corners stay
   transparent.
3. The glyph layer is alpha-composited over the shadowed tile; alpha values
   below 8 are clamped to 0; transparent pixels carry RGB565 `0x0000` and
   alpha `0x00`.
4. The 76x76 RGBA result is quantized to RGB565 (5-6-5) and emitted as
   `LV_COLOR_FORMAT_RGB565A8`, 76x76, 17328 bytes (11552-byte RGB565 plane
   followed by 5776-byte A8 alpha plane).
5. Each generated C header records the SHA-256 of the embedded tile + glyph
   SVG layers (`Embedded SVG SHA-256`), pinning the artwork to the generator
   source and allowing static tests to verify the committed arrays and
   provenance without external files.

The generator writes the committed build artifacts; IDF builds and host tests
never run it. The five generated C files are `password_icon.c`,
`password_add_icon.c`, `password_list_icon.c`, `password_input_icon.c` and
`password_delete_icon.c`.

Regeneration (dev-only):

```
python3 tools/generate_password_icons.py
```

Optional `--output-dir DIR` selects the output directory and
`--preview-dir DIR` writes unfocused (0x202020) and focused (0x404040, 1 px
white border, LV_OPA_30 white recolor) 72x72 preview PNGs plus `stats.json`
with per-icon format, alpha/coverage, SVG SHA-256, unique/non-gray colors,
luminance range and semantic palette counts. Normal firmware builds and host
tests never run this script.

## Provenance and licensing

- The five Password icons are original project artwork authored for issue
  #81 directly in `tools/generate_password_icons.py` and generated into the
  five `password_*_icon.c` files, licensed
  GPL-3.0-or-later (see the repository `LICENSE`). Variant B (matte
  palette-block tiles) is the reversible default pending user visual
  confirmation; Variant A was the alternative unified midnight-tile design.
  No third-party icon assets, fonts or emoji sets are used; the previous
  third-party notice for Password icons was removed because no assets from it
  remain. The embedded SVG SHA-256 digests above pin the exact artwork.
- Existing icon files retain their original preambles and assets. Unchanged
  color icons keep their exact arrays; the three monochrome conversions keep
  the original file header and symbol names, with a comment documenting the
  A8 conversion. No existing license notices or attributions were removed.

## Existing monochrome A8 conversions (preserved from issue #76)

`bluetooth_target.c` (76x76) and `bluetooth_on.c`/`plug_on.c` (45x45) contained
only RGB565 `0xFFFF` (white) and `0x0000` (black) pixels. Each was converted
pixel-for-pixel, without resampling, to an A8 mask of the same dimensions:

- `0xFFFF` -> alpha `0xFF` (glyph);
- `0x0000` -> alpha `0x00` (transparent background);
- no RGB565 plane, no color changes, no dimension changes.

`bluetooth_on` and `plug_on` sit on the black keyboard-info screen, so their
composited pixels are unchanged. `bluetooth_target` is displayed in the menu
container (`0x202020` unfocused, `0x404040` focused); its old opaque black
background is now transparent and shows the container background, while the
white grid glyph is unchanged and tinted white by `create_menu_icon`.
