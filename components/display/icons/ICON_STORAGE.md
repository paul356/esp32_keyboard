# Display icon storage

The display icons are LVGL 9 image descriptors backed by const C arrays. The
Password menu uses Lucide icons; the remaining icons are the existing project
assets. This note records the storage audit and conversion rules.

Issue #76 compressed the monochrome display icons to A8 masks and temporarily
replaced the five Password menu icons with A8 masks to fit the then-current
0x1f0000 (2 MB) application partition; the inventory and conversion notes
below record those changes. Issue #77 enabled 8 MB flash and expanded both OTA
app slots to 0x3f0000. Issue #79 uses that headroom to restore full-color
RGB565A8 rendering for the five Password menu icons only, keeping the issue #76
A8 compressions for `bluetooth_target`, `bluetooth_on` and `plug_on` and
keeping every other icon unchanged.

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

The current inventory below is issue #79. The only change from issue #76 is
the five Password icons: each went from A8 76x76 5776 bytes to RGB565A8 76x76
17328 bytes (+11552 bytes, +57760 bytes total). Every other file is unchanged
from issue #76. `Linked` means the map is present in the baseline
`esp32_keyboard.elf`; unlinked files are kept intact because they are still
declared in `menu_icons.h` and are referenced by commented-out menu entries.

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
| `password_add_icon.c` | `password_add_icon` | RGB565A8, 76x76, 17328 | **+11552** | Menu Add Password; Lucide `circle-plus`; full-color |
| `password_delete_icon.c` | `password_delete_icon` | RGB565A8, 76x76, 17328 | **+11552** | Menu Delete Password; Lucide `trash`; full-color |
| `password_icon.c` | `password_icon` | RGB565A8, 76x76, 17328 | **+11552** | Menu Passwords; Lucide `key-round`; full-color |
| `password_input_icon.c` | `password_input_icon` | RGB565A8, 76x76, 17328 | **+11552** | Menu Input Password; Lucide `keyboard`; full-color |
| `password_list_icon.c` | `password_list_icon` | RGB565A8, 76x76, 17328 | **+11552** | Menu List Passwords; Lucide `list`; full-color |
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

Firmware application binary after issue #79: **2,088,608 bytes (0x1fdea0)**
against the expanded `0x3f0000` (4,128,768-byte) `ota_0`/`ota_1` slots, with
**2,040,160 bytes (0x1f2160, 49%) free**. Issue #77's base binary was 2,030,848
bytes (0x1efd00, 2,097,920 bytes free); the restored Password icon payload
consumes 57,760 bytes of that headroom.

## Password Lucide icons

`tools/generate_password_icons.py` rasterizes the pinned Lucide 1.96.0 SVGs
with 4x supersampling (288x288), box-downsamples to 72x72 alpha coverage with
integer rounding, clamps alpha below 8 to 0, and centers the 72x72 glyph on the
76x76 canvas with a 2 px transparent border. This alpha coverage is unchanged
from the issue #76 A8 masks.

The RGB565 color plane is derived procedurally from that geometry: a chamfer
distance transform gives stroke depth, a shared top-left-to-bottom-right
gradient selects highlight/mid/shadow palette stops, an outer stroke outline
uses the palette edge color, and diagonal bevels add light/shadow accents.
All five icons use the same stroke weight, margin, bevel and outline finish;
only the semantic palette differs:

| Icon | Lucide name | Semantic look | Palette roles |
| --- | --- | --- | --- |
| `password_icon` | `key-round` | golden key | light gold highlight, gold body, dark gold shadow, brown edge |
| `password_add_icon` | `circle-plus` | blue/cyan add badge | pale cyan highlight, `#00AAFF` accent body, deep blue shadow, navy edge |
| `password_list_icon` | `list` | blue/white list sheet | near-white highlight, pale blue body, accent blue shadow, deep blue edge |
| `password_input_icon` | `keyboard` | gray/cyan keyboard keys | pale cyan highlight, gray-cyan body, deep teal shadow, dark slate edge |
| `password_delete_icon` | `trash` | coral/red trash can | light coral rim highlight, coral-red body, dark red shadow, maroon edge |

Transparent pixels keep RGB565 `0x0000`; glyph pixels contain dozens of unique
non-grayscale colors and a wide luminance range so the icons remain legible
and colorful on both the 0x202020 unfocused and 0x404040 focused menu
backgrounds.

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

## Provenance and licensing

- The five Password icons are from Lucide 1.96.0 (tag `1.96.0`, commit
  `92e9f3192b35c5ef10375626234e68bf29afde52`), pinned by SHA-256 in
  `tools/generate_password_icons.py` and `LUCIDE_LICENSE.txt`. The Lucide ISC
  license and Feather-derived MIT notice are copied verbatim in
  `LUCIDE_LICENSE.txt`; the icon sources and the full-color rendering
  transformation are documented there as well.
- Existing icon files retain their original preambles and assets. Unchanged
  color icons keep their exact arrays; the three monochrome conversions keep
  the original file header and symbol names, with a comment documenting the
  A8 conversion. No existing license notices or attributions were removed.

## Regeneration

- Password icons (dev-only; requires system Python 3 with PyGObject/Rsvg and
  pycairo, not a firmware or host-test dependency):
  `python3 tools/generate_password_icons.py`
  Optional `--source-dir` uses cached pinned `icons/<name>.svg` files and
  `--preview-dir` writes unfocused/focused contact-sheet PNGs plus `stats.json`
  (per-icon bytes, unique/non-gray colors, alpha coverage, luminance range).
  The script verifies all pinned SHA-256 digests and deterministically writes
  the five `password_*_icon.c` files as RGB565A8 images. The committed C arrays
  are the build artifacts; normal builds and tests never run this script.
- Monochrome existing icons are one-time conversions using the rule above
  (white pixel -> `0xFF`, black pixel -> `0x00`, same dimensions). They are
  committed build artifacts; normal builds and tests do not regenerate them.
