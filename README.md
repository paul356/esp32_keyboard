# A Smart Keyboard Based on ESP32-S3 with an Android Config APP

### Introduction
ESP32 series chips are popular IoT chips manufactured by [Espressif Inc.](https://www.espressif.com). These chips feature many easy-to-use interfaces like WiFi, Bluetooth, USB, and UART, making them suitable candidates for keyboards. This project is inspired by [MK32](https://github.com/Galzai/MK32) and [qmk_firmware](https://github.com/qmk/qmk_firmware). It started as a fork of MK32, then ported `tmk_core` and `quantum` components from QMK and rewrote many parts.

The keyboard is a 60-key design built around an ESP32-S3 module, featuring a built-in LCD screen, RGB LEDs, and a companion Android App for dynamic keymap and macro configuration.

![img](https://paul356.github.io/images/keyboard_outlook.jpg)

Merge requests are welcome. If you have advice or a feature request, please open a ticket.

### Features

#### Hardware
- 60-key layout with 3-layer mapping plus a Mouse layer, covering all 104 standard keys; full NKRO support
- Kailh Box switches and SDA-style keycaps
- LCD screen for displaying keyboard status and accessing settings
- ESP32-S3 module with BLE, WiFi, and USB connectivity
- RGB LED effects; 3.7 V NTC battery connector

#### Software
- Android App for viewing and dynamically modifying keymap layouts per layer
- Android App macro editor: define up to 32 macros with special key syntax
- BLE multi-device support with quick input-target switching (iOS not supported)
- OTA firmware update via WiFi and Web interface
- Web server for keyboard status and keymap management
- Function keys: `info`, `intro`, `hotspot`, `toggle_nkro`, `clear_bonds`, `toggle_broadcast`
- Mouse emulation over USB and BLE: cursor movement with acceleration, left/right click
- Open-source firmware with deep customization support

### LCD Interface

The keyboard has an LCD in the upper-right corner. By default it shows the **input info screen** (key count, caps-lock, WiFi/BLE status, power). Rotating the knob activates the settings menu:

```
├── Input Info
│   ├── Input Info Screen (default)
│   └── Reset Key Counter
├── BLE Settings
│   ├── Enable / Disable BLE
│   ├── BLE Pairing Screen
│   └── Switch Input Target
├── WiFi Settings
│   ├── Enable / Disable WiFi
│   └── WiFi Configuration
└── LED Settings
    ├── Enable / Disable LED
    └── LED Mode Selection
```

Navigate the menu by rotating the knob (left/right) to move between items, pressing **Enter** to select, and pressing **Esc** to go back. The keyboard captures all key input while the menu is active; press **Esc** repeatedly or wait 5 seconds to return to the input info screen.

### Android App

The Android App connects to the keyboard over BLE (the keyboard must be **paired but not connected** in Android Bluetooth settings before launching the App).

- **Keymap tab** — Displays all layers. Long-press **Sync** to scan for keyboards; short-press **Sync** to fetch or push the keymap. The **+** button saves/restores keymap snapshots. Tap a key to open the keycode editor dialog.
- **Macros tab** — Define up to 32 macros. Macros are plain text with optional escape sequences (see [Keycode Types / MA](#keycode-types) below).

### Keycode Types

| Type | Description |
|------|-------------|
| **BS** | Basic keycode — one of the standard 104-key keycodes |
| **MD** | Modifier + basic key combination (e.g. Shift+A) |
| **LT** | Layer-tap: hold to activate a layer, tap to send a basic keycode |
| **TO** | Permanently activate a layer |
| **MO** | Momentarily activate a layer while held (default for Super/Fn keys) |
| **DF** | Set the default (always-active) layer |
| **TG** | Toggle a layer on/off |
| **MT** | Modifier-tap: hold for a modifier key (Ctrl/Shift/Alt/GUI), tap for a basic keycode |
| **MA** | Macro key — triggers one of 32 user-defined macros |
| **FT** | Function key — triggers a built-in keyboard function |

#### Macro Escape Syntax

Macros can contain special characters. Users can put ALT, SHFIT, CTRL, ENTER, ESC, .etc in the macros through escape syntax.

| Sequence | Meaning |
|----------|---------|
| `\d` | Delete key |
| `\b` | Backspace key |
| `\t` | Tab key |
| `\e` | Esc key |
| `\)` | Literal `)` inside a modifier group |
| `\lshift(...)` | Hold Left Shift while sending `...` |
| `\rshift(...)` | Hold Right Shift while sending `...` |
| `\lctrl(...)` | Hold Left Ctrl while sending `...` |
| `\rctrl(...)` | Hold Right Ctrl while sending `...` |
| `\lalt(...)` | Hold Left Alt while sending `...` |
| `\ralt(...)` | Hold Right Alt while sending `...` |
| `\lgui(...)` | Hold Left GUI while sending `...` |
| `\rgui(...)` | Hold Right GUI while sending `...` |

Sequences can be nested, e.g. `\lctrl(\lalt(\d))` for Ctrl+Alt+Delete.

### Mouse Emulation

The default keymap adds a fourth layer, **Mouse** (layer 3). Existing layers 0–2 keep their existing non-transparent keys; the only changed layer slot is layer 2, row 0, column 3 (the `3` key position), previously transparent and now bound to `TG(3)` (layers 0 and 1 are fully unchanged). Stored NVS layouts from the 3-layer version are upgraded on boot by preserving layers 0–2 and appending the default Mouse layer; **Restore** / `nvs_reset_layouts()` returns all four default layers.

- **Enter/exit:** hold **Fn(2)** (`MO(2)`, right of Space) and press **3** to toggle Mouse mode (`TG(3)`). While Mouse mode is active, the **Esc** position is also bound to `TG(3)` so you can always leave; pressing Fn(2)+3 again also toggles it off. The Mouse layer is transparent except for the mouse keys and the exit key, so other keys keep working and normal typing is unchanged outside the mode.
- **Cursor movement:** the arrow-cluster positions on the Mouse layer send relative mouse motion — **Up** (row 1, col 8), **Left** (row 2, col 7), **Down** (row 2, col 8), **Right** (row 2, col 9). Hold adjacent directions for diagonal movement. Holding a direction starts at ~1 px/report and accelerates to 20 px/report over roughly 0.5 s (50 repeats at a ~10 ms interval; this is approximate and follows the ~5 ms main-loop granularity); releasing stops immediately with a zero-motion report.
- **Buttons:** **Left click** is on the `;` position (row 2, col 10) and **Right click** on the `'` position (row 2, col 11). Holding a button key keeps it pressed (drag); releasing sends the button-up report. Leaving Mouse mode clears all mouse state so buttons cannot stay stuck.
- **Transports:** mouse reports use HID Report ID 2 on both USB composite HID and BLE HID and follow the existing report-target routing (USB, BLE, or Broadcast). Changing the report target, BLE active connection, or BLE broadcast mode releases held mouse state on the previously used route before switching; BLE deinit clears local mouse state without posting to the tearing-down stack. Existing boot keyboard, 6KRO and NKRO reports and interfaces are unchanged.
- **Remapping:** mouse keys are normal remappable keycodes (`KC_MS_UP`, `KC_MS_DOWN`, `KC_MS_LEFT`, `KC_MS_RIGHT`, `KC_MS_BTN1`, `KC_MS_BTN2`, `KC_MS_BTN3`–`KC_MS_BTN5`, `KC_MS_WH_*`, `KC_MS_ACCEL0`–`KC_MS_ACCEL2`), shown as `BS MS_UP`, `BS MS_BTN1`, etc. in layout JSON and the keymap editor, and the layer toggle is a normal `TG 3` binding. No scroll wheel keys (`KC_MS_WH_*`) are mapped by default; they remain available standard remappable keycodes if assigned by the user.

### Build Process
It builds with esp-idf 5.4. In order to support multiple device connection I have modified the esp-idf. The PR is sent but didn't move forward. The changed esp-idf can be downloaded from this [branch]](https://github.com/paul356/esp-idf/tree/v5.4-with-multi-hidd-conn). If you have esp-idf set up run following commands to build the firmware. Note `get_idf` is the bash alias for entering esp-idf environment.

```
git clone https://github.com/paul356/esp32_keyboard.git
get_idf
idf.py set-target esp32s3
idf.py build
idf.py flash # Please hold BOOT low to put ESP32S3 in download mode
```

In `build` directory you will find the bin file `esp32_keyboard.bin`. Flash this firmware to your ESP32S3 development board. Be aware I repurpose the TX0/RX0 ports of ESP32S3, UART0 won't output debug logs by default.

### License
tmk_core and quantum are licensed under GPL-2.0 or latter. The new code is licensed under GPL-3.0 and latter. Please refer to each file for adopted licenses.
