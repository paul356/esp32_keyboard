# Display icon storage

The display icons are LVGL 9 image descriptors backed by const C arrays. The
five Password menu icons are original project unified neutral-palette
rounded-tile pictograms (issue #83 redesign, GPL-3.0-or-later); the remaining
icons are the existing project assets. This note records the storage audit,
style and conversion rules.

Issue #76 compressed the monochrome display icons to A8 masks and temporarily
replaced the five Password menu icons with A8 masks to fit the then-current
0x1f0000 (2 MB) application partition; the inventory and conversion notes
below record those changes. Issue #77 enabled 8 MB flash and expanded both OTA
app slots to 0x3f0000. Issue #79 used that headroom to restore full-color
RGB565A8 rendering for the five Password menu icons only, keeping the issue
#76 A8 compressions for `bluetooth_target`, `bluetooth_on` and `plug_on` and
keeping every other icon unchanged. Issue #81 restyled only the five Password
icons as per-icon colored palette-block rounded-tile pictograms; issue #83
supersedes the #81 Variant B design with a unified neutral restrained dark
tile, warm-white/cream glyphs and one gold accent (including a key + circular
plus badge for Add Password). The dimensions, RGB565A8 format and 17328-byte
size of all five icons are unchanged.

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

The current inventory below is issue #83. All icon formats and byte sizes are
unchanged from issue #79/#80; issue #83 only replaces the pixel content and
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
| `password_add_icon.c` | `password_add_icon` | RGB565A8, 76x76, 17328 | **+11552** | Menu Add Password; custom unified neutral tile, golden key + small warm-white circular plus badge |
| `password_delete_icon.c` | `password_delete_icon` | RGB565A8, 76x76, 17328 | **+11552** | Menu Delete Password; custom unified neutral tile, warm-white trash can with gold lid/handle/ribs |
| `password_icon.c` | `password_icon` | RGB565A8, 76x76, 17328 | **+11552** | Menu Passwords; custom unified neutral tile, golden key |
| `password_input_icon.c` | `password_input_icon` | RGB565A8, 76x76, 17328 | **+11552** | Menu Input Password; custom unified neutral tile, warm-white keyboard with gold spacebar |
| `password_list_icon.c` | `password_list_icon` | RGB565A8, 76x76, 17328 | **+11552** | Menu List Passwords; custom unified neutral tile, warm-white checklist with gold header/bullets |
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

Firmware application binary after issue #81/#83: **2,088,608 bytes
(0x1fdea0)** against the expanded `0x3f0000` (4,128,768-byte) `ota_0`/`ota_1`
slots, with **2,040,160 bytes (0x1f2160, 49%) free**. Issue #77's base binary
was 2,030,848 bytes (0x1efd00, 2,097,920 bytes free); the restored Password
icon payload consumes 57,760 bytes of that headroom. Issue #83 changes only
icon pixel content/provenance, so the linked icon payload size is unchanged.
The ELF contains all five `password_*_icon` descriptors and their 17328-byte
`password_*_icon_map` arrays (each `0x43b0` bytes).

## Password unified neutral-palette icons (issue #83)

The #81 Variant B per-icon colored palette-block tiles are superseded by the
issue #83 restrained neutral family. `tools/generate_password_icons.py` draws
the five Password icons as original flat matte SVG layers embedded in the
generator (project GPL-3.0-or-later):

- **One shared rounded-square tile**: a full 76x76 midnight-navy tile
  (`#1E3247`, RGB565 `0x2189`, decoded `#21304A`) with corner radius 9 px and
  transparent rounded corners (matching the rounded-square tile footprint of
  `games_icon`, `info_icon`, `keyboard_icon`, `wifi_icon` and `switch_icon`,
  and the measured `switch_icon` corner profile). The same exact tile color is
  used by all five icons; there are no per-icon tile hues and no gradient,
  sheen, rim or glossy bevel.
- **Shared contour and matte palette**: every glyph has a thick dark-navy
  contour (`#0B1622`, 2.5-2.8 px stroke), at most three flat fill tones from
  warm white `#F5F0E5`, warm-white shade `#D8D0BF`, gold `#F2BE4A` and gold
  shade `#C98A26`, plus a small tight shadow (blurred glyph alpha, 5x5
  Gaussian with sigma 0.8 px, offset 1.2 px right / 1.5 px down, 22% dark
  navy). There are no top-left highlights or glossy accents.
- **Semantic shapes, one family**: Passwords is a golden key; Add Password is
  a smaller golden key with a small warm-white circular plus badge (dark-navy
  plus) at the lower right so it reads as key + plus rather than a standalone
  or medical cross; List Passwords is a warm-white checklist with a gold
  header and bullets; Input Password is a warm-white keyboard with dark keys
  and a gold spacebar; Delete Password is a warm-white trash can with a gold
  lid, handle and ribs.

| Icon | Tile (all five) | Shape / semantic look | Fill tones (max 3) + contour | Embedded SVG SHA-256 |
| --- | --- | --- | --- | --- |
| `password_icon` | `#1E3247` | golden diagonal key (round bow, shaft, two teeth) | `#F2BE4A`/`#C98A26` gold, `#0B1622` contour | `29e49ffd8ef39dacd5d2544e7b7162497899ebb0df42f96b6c1ca32f1590b8b6` |
| `password_add_icon` | `#1E3247` | smaller golden key plus small lower-right warm-white circular badge with dark-navy plus | `#F2BE4A`/`#C98A26` gold, `#F5F0E5` badge, `#0B1622` contour | `73a065a3d58ac779ca1fda5b7e6bd2ba63d24ccc364f4215ab4257c8b3abc021` |
| `password_list_icon` | `#1E3247` | warm-white checklist page with gold header and bullets, dark-navy bars | `#F5F0E5` page, `#F2BE4A` accent, `#0B1622` contour/bars | `fa3f66d421415bc30f4722362b40d1d646d7620b471515901bf91ace4f84f26e` |
| `password_input_icon` | `#1E3247` | warm-white keyboard with dark-navy keys and gold spacebar | `#F5F0E5` body, `#D8D0BF` base shade, `#F2BE4A` spacebar, `#0B1622` contour/keys | `04d3aa933680c445c0c7ecdee54c3e31ab790d3a5d6431a6ba24a3ccadc0ab85` |
| `password_delete_icon` | `#1E3247` | warm-white trash can with gold lid, handle and ribs | `#F5F0E5` body, `#F2BE4A` accents, `#0B1622` contour | `c427c1866e90b32f562fbafbb7ddbb1981890f4dc63093e9fca163e8d27b61b7` |

At 72x72 all five remain legible with flat-tile luminance ranges of
173.7-221.7 levels in the source plane, 50-125 unique colors, 634-1382
non-tile dark contour pixels, and glyph bounding boxes 40-62 px wide/tall
inside the shared tile. The Add Password badge warm-white pixels are confined
to the lower-right quadrant (`x=42-63`, `y=41-62`, centroid `52.5, 51.5`),
while its gold key occupies the upper-left (`x=15-50`, `y=21-43`), and its
glyph mask differs from the plain Passwords key by 83% symmetric-difference
fraction. On the focused menu the existing `LV_OPA_30` white recolor
lightens the color plane; measured 72x72 focus retention keeps 79-83% of the
luminance range and 37-41% of mean saturation, with tile/primary-glyph
contrast 7.6-11.5:1 unfocused and 3.5-4.6:1 focused, so both states remain
legible under the existing white focus wash.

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
white border, exact `lv_draw_sw_img.c` RGB565 white recolor at `LV_OPA_30`)
72x72 preview PNGs plus `stats.json` with per-icon format, alpha/coverage,
SVG SHA-256, unique/non-gray colors, luminance range and semantic palette
counts. Normal firmware builds and host tests never run this script.

## Provenance and licensing

- The five Password icons are original project artwork authored for issue
  #81 and redesigned for issue #83 directly in
  `tools/generate_password_icons.py` and generated into the five
  `password_*_icon.c` files, licensed GPL-3.0-or-later (see the repository
  `LICENSE`). The issue #81 Variant B per-icon colored tiles are superseded by
  the issue #83 neutral-palette design. No third-party icon assets, fonts or emoji
  sets are used; the previous third-party notice for Password icons was
  removed because no assets from it remain. The embedded SVG SHA-256 digests
  above pin the exact artwork.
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
