# Display icon storage

The display icons are LVGL 9 image descriptors backed by const C arrays. The
Password menu uses Lucide icons; the remaining icons are the existing project
assets. This note records the storage audit and the conversion rules used to
fit the Lucide icons inside the then-current 0x1f0000 (2 MB) application
partition without changing partition, flash, OTA or sdkconfig settings.
Issue #77 later enabled 8 MB flash and expanded both OTA app slots to
0x3f0000; the icon-compression history below is preserved as recorded.

## Supported compact format

The firmware builds LVGL 9 with `CONFIG_LV_DRAW_SW_SUPPORT_A8=y` and
`CONFIG_LV_USE_IMAGE=y`. `LV_COLOR_FORMAT_A8` stores one 8-bit coverage byte per
pixel (`w * h` bytes) and is decoded directly from the const array without an
RGB color plane. The image descriptor leaves `header.stride` omitted (zero),
which LVGL's legacy variable-image path converts to `w` bytes per row for A8.
A8 masks take their draw color from the `image_recolor` style property (not
only `image_recolor_opa`), so every A8 consumer in the display component sets
`image_recolor` to white unconditionally:
`keyboard_gui_nonleaf_menu.c` (`create_menu_icon`) and
`keyboard_gui_keyboard_info.c` (`ble_status_img`, `power_status_img`).
Color icons ignore `image_recolor` while `image_recolor_opa` is transparent;
the focused menu highlight still applies `LV_OPA_30` white recolor and the
existing border/background. No A4 or indexed format is used: A8 keeps full
8-bit antialiasing, stays on LVGL's direct variable-image path (no decode
allocation), and avoids palette complexity.

## Before / after inventory

Round-1 head (`5e44f93`) is the "before" for the five Password icons
(RGB565A8); base `a08b82d` is the "before" for the existing icons. `Linked`
means the map is present in the baseline `esp32_keyboard.elf`; unlinked files
are kept intact because they are still declared in `menu_icons.h` and are
referenced by commented-out menu entries.

| File | Symbol | Before (format, dims, bytes) | After (format, dims, bytes) | Saved | Linked / consumer |
| --- | --- | --- | --- | ---: | --- |
| `advanced_icon.c` | `advanced_icon` | RGB565, 76x76, 11552 | RGB565, 76x76, 11552 | 0 | Unlinked (commented-out menu entry) |
| `battery_charge.c` | `battery_charge` | RGB565, 45x45, 4050 | RGB565, 45x45, 4050 | 0 | Keyboard info power status |
| `battery_normal.c` | `battery_normal` | RGB565, 45x45, 4050 | RGB565, 45x45, 4050 | 0 | Keyboard info power status |
| `bluetooth_icon.c` | `bluetooth_icon` | RGB565, 76x76, 11552 | RGB565, 76x76, 11552 | 0 | Menu Bluetooth; Bluetooth toggle screen |
| `bluetooth_off.c` | `bluetooth_off` | RGB565, 45x45, 4050 | RGB565, 45x45, 4050 | 0 | Keyboard info BLE status |
| `bluetooth_on.c` | `bluetooth_on` | RGB565, 45x45, 4050 | **A8, 45x45, 2025** | **2025** | Keyboard info BLE status; white `image_recolor` |
| `bluetooth_pc_pair_icon.c` | `bluetooth_pc_pair` | RGB565A8, 76x76, 17328 | RGB565A8, 76x76, 17328 | 0 | Menu Pair Keyboard; Bluetooth pairing screen |
| `bluetooth_target.c` | `bluetooth_target` | RGB565, 76x76, 11552 | **A8, 76x76, 5776** | **5776** | Menu Report Target; white `image_recolor` |
| `games_icon.c` | `games_icon` | RGB565, 76x76, 11552 | RGB565, 76x76, 11552 | 0 | Menu Games |
| `info_icon.c` | `info_icon` | RGB565, 76x76, 11552 | RGB565, 76x76, 11552 | 0 | Menu About |
| `keyboard_icon.c` | `keyboard_icon` | RGB565, 76x76, 11552 | RGB565, 76x76, 11552 | 0 | Menu Keyboard Mode |
| `keyboard_lock_icon.c` | `keyboard_lock_icon` | RGB565A8, 76x76, 17328 | RGB565A8, 76x76, 17328 | 0 | Unlinked (commented-out menu entry) |
| `keyboard_logging_icon.c` | `keyboard_logging_icon` | RGB565A8, 76x76, 17328 | RGB565A8, 76x76, 17328 | 0 | Unlinked (commented-out menu entry) |
| `keyboard_meter_icon.c` | `keyboard_meter_icon` | RGB565A8, 76x76, 17328 | RGB565A8, 76x76, 17328 | 0 | Keyboard Meter screen |
| `keyboard_reset_meter_banner.c` | `keyboard_reset_meter_banner` | RGB565, 228x76, 34656 | RGB565, 228x76, 34656 | 0 | Reset Meter banner |
| `keyboard_reset_meter_icon.c` | `keyboard_meter_reset_icon` | RGB565A8, 76x76, 17328 | RGB565A8, 76x76, 17328 | 0 | Menu Reset Meter |
| `led_icon.c` | `led_icon` | RGB565, 76x76, 11552 | RGB565, 76x76, 11552 | 0 | Menu LED |
| `led_pattern_icon.c` | `led_pattern_icon` | RGB565A8, 76x76, 17328 | RGB565A8, 76x76, 17328 | 0 | Menu LED Pattern |
| `lower_case_letter.c` | `lower_case_letter` | RGB565, 45x45, 4050 | RGB565, 45x45, 4050 | 0 | Keyboard info caps status |
| `password_add_icon.c` | `password_add_icon` | RGB565A8, 76x76, 17328 | **A8, 76x76, 5776** | **11552** | Menu Add Password; Lucide `circle-plus`; white `image_recolor` |
| `password_delete_icon.c` | `password_delete_icon` | RGB565A8, 76x76, 17328 | **A8, 76x76, 5776** | **11552** | Menu Delete Password; Lucide `trash`; white `image_recolor` |
| `password_icon.c` | `password_icon` | RGB565A8, 76x76, 17328 | **A8, 76x76, 5776** | **11552** | Menu Passwords; Lucide `key-round`; white `image_recolor` |
| `password_input_icon.c` | `password_input_icon` | RGB565A8, 76x76, 17328 | **A8, 76x76, 5776** | **11552** | Menu Input Password; Lucide `keyboard`; white `image_recolor` |
| `password_list_icon.c` | `password_list_icon` | RGB565A8, 76x76, 17328 | **A8, 76x76, 5776** | **11552** | Menu List Passwords; Lucide `list`; white `image_recolor` |
| `plug_on.c` | `plug_on` | RGB565, 45x45, 4050 | **A8, 45x45, 2025** | **2025** | Keyboard info power status; white `image_recolor` |
| `snake_icon.c` | `snake_icon` | RGB565, 76x76, 11552 | RGB565, 76x76, 11552 | 0 | Menu Snake |
| `switch_icon.c` | `switch_icon` | RGB565A8, 76x76, 17328 | RGB565A8, 76x76, 17328 | 0 | Menu Toggle Bluetooth/WiFi/LED; toggle screens |
| `upper_case_letter.c` | `upper_case_letter` | RGB565, 45x45, 4050 | RGB565, 45x45, 4050 | 0 | Keyboard info caps status |
| `wifi_icon.c` | `wifi_icon` | RGB565, 76x76, 11552 | RGB565, 76x76, 11552 | 0 | Menu WiFi; WiFi toggle screen |
| `wifi_off.c` | `wifi_off` | RGB565, 45x45, 4050 | RGB565, 45x45, 4050 | 0 | Keyboard info WiFi status |
| `wifi_on.c` | `wifi_on` | RGB565, 45x45, 4050 | RGB565, 45x45, 4050 | 0 | Keyboard info WiFi status |
| `wifi_setting_icon.c` | `wifi_setting_icon` | RGB565, 76x76, 11552 | RGB565, 76x76, 11552 | 0 | Menu WiFi Settings |

All 32 `.c` icon files: **394,562 -> 326,976 bytes (-67,586 bytes)**.
Linked firmware icon payload (all files actually pulled into the ELF):
**348,354 -> 280,768 bytes (-67,586 bytes)** relative to round 1; versus the
baseline linked payload of 261,714 bytes this is a net increase of 19,054
bytes, leaving room under the 22,016-byte application budget of the
then-current 0x1f0000 slot (issue #77 now provides a 0x3f0000 slot on 8 MB
flash). The three unlinked files account for 46,208 unchanged bytes not
present in the ELF.

## Conversion rules

### Existing monochrome icons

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

### Password Lucide icons

`tools/generate_password_icons.py` rasterizes the pinned Lucide 1.96.0 SVGs
and emits 76x76 A8 masks. The alpha coverage (4x supersampling, box
downsample, threshold 8, 72x72 glyph centered with a 2px transparent border)
is identical to round 1; only the 2-byte RGB565 color plane was removed
(17328 -> 5776 bytes per icon, saving 11552 bytes each). At draw time
`create_menu_icon` supplies white through `image_recolor`.

## Provenance and licensing

- The five Password icons are from Lucide 1.96.0 (tag
  `92e9f3192b35c5ef10375626234e68bf29afde52`), pinned by SHA-256 in
  `tools/generate_password_icons.py` and `LUCIDE_LICENSE.txt`. The Lucide ISC
  license and Feather-derived MIT notice are copied verbatim in
  `LUCIDE_LICENSE.txt`; the icon sources and rendering transformation are
  documented there as well.
- Existing icon files retain their original preambles and assets. Unchanged
  color icons keep their exact arrays; the three monochrome conversions keep
  the original file header and symbol names, with a comment documenting the
  A8 conversion. No existing license notices or attributions were removed.

## Regeneration

- Password icons (dev-only; requires system Python 3 with PyGObject/Rsvg and
  pycairo, not a firmware or host-test dependency):
  `python3 tools/generate_password_icons.py`
  Optional `--source-dir` uses cached pinned `icons/<name>.svg` files and
  `--preview-dir` writes preview PNGs. The script verifies the pinned
  SHA-256 digests and deterministically writes the five
  `password_*_icon.c` files.
- Monochrome existing icons are one-time conversions using the rule above
  (white pixel -> `0xFF`, black pixel -> `0x00`, same dimensions). They are
  committed build artifacts; normal builds and tests do not regenerate them.
