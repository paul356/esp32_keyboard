# A Smart Keyboard Based on ESP32-S3 with an Android Config APP

### Introduction
ESP32 series chips are popular IoT chips manufactured by [Espressif Inc.](https://www.espressif.com). These chips feature many easy-to-use interfaces like WiFi, Bluetooth, USB, and UART, making them suitable candidates for keyboards. This project is inspired by [MK32](https://github.com/Galzai/MK32) and [qmk_firmware](https://github.com/qmk/qmk_firmware). It started as a fork of MK32, then ported `tmk_core` and `quantum` components from QMK and rewrote many parts.

The keyboard is a 60-key design built around an ESP32-S3 module, featuring a built-in LCD screen, RGB LEDs, and a companion Android App for dynamic keymap and macro configuration.

![img](https://paul356.github.io/images/keyboard_outlook.jpg)

Merge requests are welcome. If you have advice or a feature request, please open a ticket.

### Features

#### Hardware
- 60-key layout with 3-layer mapping, covering all 104 standard keys; full NKRO support
- Kailh Box switches and SDA-style keycaps
- LCD screen for displaying keyboard status and accessing settings
- ESP32-S3 module with BLE, WiFi, and USB connectivity
- RGB LED effects; 3.7 V NTC battery connector

#### Software
- Android App for viewing and dynamically modifying keymap layouts per layer
- Android App macro editor: define up to 32 macros with special key syntax
- BLE multi-device support with quick input-target switching; HOGP single-service/encrypted-HID compatibility for iOS/iPadOS (hardware validation pending, see below)
- OTA firmware update via WiFi and Web interface
- Web server for keyboard status and keymap management
- Function keys: `info`, `intro`, `hotspot`, `toggle_nkro`, `clear_bonds`, `toggle_broadcast`, `input_password`
- Mouse emulation over USB and BLE: cursor movement with acceleration, left/right click
- Secure on-device password manager: local-password protected encrypted passwords with plaintext name metadata in NVS, typed to the active USB/BLE report target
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
├── LED Settings
│   ├── Enable / Disable LED
│   └── LED Mode Selection
└── Passwords
    ├── Add Password
    ├── List Passwords
    ├── Input Password
    └── Delete Password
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

### Password Manager

The **Passwords** menu keeps website passwords encrypted on the keyboard and types them into the active host after local authentication. Names are plaintext non-secret metadata (like `gopass list`) and are visible in the list without the local password; passwords stay encrypted and are never shown. Nothing is sent to the host until a password is explicitly unlocked and selected.

#### Menu flow
- **Add Password** — On first use, set a local password (8–64 printable ASCII characters, no spaces) and enter it twice; both entries are masked. On later adds, enter the local password first. Then enter a memorable name (1–24 printable ASCII characters) and press Enter. On the create screen, choose **Generate** (default) or **Manual** with Left/Right (or Tab); Enter runs the focused action.
  - Generate mode shows four checkbox-like character-set controls, all checked by default for every new Add Password session: `[x] Uppercase (A-Z)`, `[x] Lowercase (a-z)`, `[x] Digits (0-9)` and `[x] Symbols (!@#$...)`.
  - Up/Down (or the rotary encoder, clockwise = down / counter-clockwise = up) moves the `>` focus indicator between the checkboxes and the `Continue: Generate` action. Enter toggles the focused checkbox, or generates the password when `Continue: Generate` is focused. Attempting to clear the last checked set is rejected and shows `Keep at least one set` while keeping at least one set checked.
  - Generate creates a 16-character password from the ESP32 CSPRNG (`esp_fill_random`) using only the checked character sets, guaranteeing at least one character from every checked set and filling the rest from their union before shuffling.
  - Manual hides the character-set checkboxes (they are ignored), accepts 8–64 printable ASCII characters without spaces, and continues to manual entry with Enter.
  - The character-set checkboxes apply only to the password being created: the selection is not stored in NVS, resets to all four checked when Add Password is opened again, and there is no separate Character Sets settings menu item.
  - The record is saved under the lowest free numeric ID from 1 to 99; the screen confirms the assigned ID and name.
- **List Passwords** — No local password is required. The keyboard reads saved plaintext name metadata directly from NVS and shows a scrollable list of `ID name` entries (three rows fit the 284x76 panel with title and page footer; Up/Down or Left/Right scrolls). Passwords are not decrypted or displayed. Names are cleared from RAM on exit or timeout. A structurally valid record whose plaintext name was tampered will display that tampered name here because names are not authenticated until password decryption; truncated or structurally invalid records fail parsing and show an error instead of partial/garbage data.
- **Input Password** — Enter the numeric password ID (1–99) first. An unknown ID shows an error and does not prompt for the local password or output anything. Then enter the local password (masked). A wrong password shows an error and applies the lockout policy; nothing is output. On success only the password ciphertext is decrypted and validated; the selected HID report target's readiness is checked before typing, and if it is not ready an error is shown instead of "Typed". Typing runs on a dedicated output worker task while the driver loop keeps draining BLE/Broadcast report events; the screen shows `Typing...`, ignores menu keys, and only shows a success confirmation after the worker completes successfully. The password is copied to worker-owned memory, typed to the currently active HID report target (USB, BLE or Broadcast, without changing the Report Target), and wiped from RAM; failure or mid-typing disconnect is shown as an error. Before accepting the job and again at output start/end, readiness mirrors actual routing: USB requires USB stack readiness for USB/Broadcast targets or the legacy fallback when BLE is disabled; BLE requires BLE enabled, stack ready and an active connected HID host for BLE/Broadcast targets. A BLE target with BLE enabled but no connected host is reported not ready and does not fall back to USB. On the output-worker path, USB endpoint waits/retries are bounded to 100 ms per report; USB loss or timeout aborts the job, wipes the password, shows `Typing failed`, and releases the single-flight output job so the next Input works. Normal keyboard reporting keeps its original wait behavior.
- **Delete Password** — Enter the local password, enter the ID to delete, then confirm with Enter (`Yes`) or cancel with Backspace (`No`). Only that record is erased.
- **Esc** cancels the current screen and wipes secrets; the normal 5-second menu timeout also returns to the input info screen and wipes secrets. While the menu is active, keyboard text entry is consumed by the menu and is never forwarded to the host; password and local-password fields are always shown as `*`.

#### Direct input function key (`FT input_password`)

The built-in `input_password` function key starts the password-output flow directly from normal typing, without opening the menu or using the rotary encoder. On the default keymap, Layer 2 row 0 columns 0–2 and 4 (the `Esc`, `1`, `2`, `4` key positions, activated with **Fn(2)** = `MO(2)` to the right of Space) are `FT intro`, `FT info`, `FT hotspot`, and `FT input_password`. In particular **Fn(2)+4** triggers `input_password`. Like other function keys, `FT input_password` is a normal remappable keycode in layout JSON and the keymap editor. Changing the default map only affects fresh/default layouts: stored NVS layouts are not overwritten, so existing layouts can remap `FT input_password` or use **Restore** / `nvs_reset_layouts()` to restore defaults.

- **Trigger:** pressing `FT input_password` is consumed by the firmware and sends no character or HID report to the host; it opens the password picker screen on the LCD even if the menu is inactive.
- **Picker:** stored records are shown as `ID` and plaintext name in ascending ID order (up to three rows fit the 284x76 panel, with a page/selection footer when there are more rows). Up/Down (or the encoder) moves the highlighted selection with wrap-around; Enter selects the highlighted ID; Esc cancels back to normal typing and wipes secrets. Picker key events refresh the menu inactivity timer, and the normal 5-second inactivity timeout also returns to keyboard mode and wipes secrets. If no records are saved, the screen shows an explicit empty state; Esc or the inactivity timeout exits, no local-password prompt is shown and nothing is output.
- **Local password:** after confirming an ID, the selected ID is used directly with a masked local-password prompt (`ID 02 local password` + `*` per character); the ID is not typed again. Validation, wrong-password errors, the RAM-only 60 s+doubling lockout policy and `Locked Ns` display match the menu flow. Esc cancels and wipes sensitive RAM.
- **Output:** after successful verification the existing report-target readiness check and asynchronous output worker are used unchanged: the decrypted password is typed only to the current Report Target (never auto-switched), the screen shows `Typing ID 02 to host...`, menu keys are ignored while `Typing...` is active, and completion shows `Typed ID 02 to host` or `Typing ID 02 failed`. Plaintext buffers are wiped after queuing, on error/lockout/cancel and on screen exit. After completion Enter opens a fresh picker and Esc returns to normal typing.
- **No encoder required:** the full picker flow works with only the normal keyboard navigation keys (`Up`/`Down`, `Enter`, `Esc`, and character keys for the local password). The rotary encoder still works for compatibility but is not required.
- **Vs. the menu `Input Password` entry:** `Passwords -> Input Password` remains unchanged and is still reached through the LCD menu; it asks you to type the numeric ID manually and then the local password. `FT input_password` is an additional direct entry point that opens the ID picker from normal typing first, then asks only for the local password for the already-selected ID, and shares the same verification, lockout and output path.

#### Crypto and storage model
- All vault data lives in a dedicated NVS namespace `pwvault` (`meta` for vault metadata and `r01`–`r99` for records). No plaintext password or local password is ever written to NVS; password names are deliberately stored as plaintext metadata.
- **Metadata** contains a random 16-byte salt, a PBKDF2 iteration count (20,000 by default), and a random 32-byte vault key wrapped with AES-256-GCM. The key-encryption key is derived from the local password with PBKDF2-HMAC-SHA256; a wrong local password fails the GCM authentication of the wrapped key.
- **Records** (format v2) store the name as plaintext metadata in the record header and encrypt only the password bytes with AES-256-GCM under the vault key using a fresh random 12-byte nonce for every save. The entire header (magic, format version, record ID, name length and name bytes) is bound as GCM additional authenticated data (AAD). Plaintext names are not authenticated until password decryption: a structurally valid tampered name is shown in the locked list (metadata-only reads), while decrypting the password fails the GCM AAD check closed with no plaintext output. Truncated or structurally invalid blobs fail parsing and are reported as errors; the stored blob contains only the header, nonce, password ciphertext and tag.
- All random bytes (salt, vault key, record nonces and generated passwords) come from `esp_fill_random`; there is no ECB mode, static IV or plaintext fallback. The encryption uses ESP-IDF's mbedTLS (PBKDF2-HMAC-SHA256 and AES-256-GCM).
- **Lockout (v1)** — After 5 consecutive failed local-password attempts, local-password entry is locked for 60 seconds. After the lock expires, each further failure doubles the lock duration (120 s, 240 s, … capped at 3600 s). A successful unlock resets the failure counter and lock. Attempts while locked are rejected without running PBKDF2/decryption. Lockout state is kept in RAM only and resets on reboot.
- Metadata/records have magic and version fields; truncated or structurally invalid records fail parsing and are reported as an error. Password decryption authenticates the full record header and name as GCM AAD and fails closed on name/header tamper. Records and metadata persist in NVS across reboots. Listing reads plaintext names while locked; password decrypt and delete require an unlocked vault.

#### BLE encrypted vault backup (read-only GATT)

The existing layout service UUID `0x181C` exposes a read-only encrypted backup interface over a bonded, encrypted BLE link. All three characteristics use encrypted-link permissions only (`ESP_GATT_PERM_READ_ENCRYPTED` / `ESP_GATT_PERM_WRITE_ENCRYPTED`); there is no unencrypted/bondless access. The interface exposes only raw NVS ciphertext blobs; it never exposes plaintext passwords, the local password, the derived KEK or the unwrapped vault key, never decrypts, never unlocks or changes unlock/lockout state, and performs no NVS writes (no restore/delete/import).

- `0xE103` **backup index** (read-only): returns a 13-byte little-endian bitmask for IDs `1..99`; bit `id-1` is set only when a structurally valid raw record blob (`rNN`) exists. Names and plaintext are not included. An uninitialized, empty or corrupt-metadata vault returns 13 zero bytes (orphan records are not exposed).
- `0xE102` **backup select** (write-only): a 4-byte write `[selector, offset_lo, offset_hi, 0]` selects the raw metadata blob (`selector` 0) or record `rNN` (`selector` 1..99); `offset` is an absolute little-endian 16-bit byte offset into that blob. The reserved byte must be 0. Selector, reserved byte, blob existence/structure and offset are validated and the selection is cached per BLE connection. Malformed length, non-zero reserved byte, invalid/absent/corrupt selector or out-of-range offset clear any previous selection (fail closed). Selector writes always complete with an ATT response; after a failed select the next data read is empty.
- `0xE101` **backup data** (read-only): returns at most one ATT-safe chunk of the selected blob at the selected offset: `min(remaining, 512, MTU - 1)` bytes (default MTU 23 → 22 bytes). Reads do not auto-advance or change the selection; the client writes a new SELECT with the next absolute offset before each DATA read. An offset at or past the end of the blob returns an empty response, and offsets never read beyond the blob. A read request with a non-zero ATT read offset returns an empty response (manual select+chunk protocol). Reading without a valid selection returns empty.
- Selector 0 returns the raw NVS metadata blob (`PM_META_BLOB_LEN`, 84 bytes). Selectors 1..99 return the raw NVS record blob (`rNN`, record format v2, at most `PM_RECORD_BLOB_MAX`, currently 121 bytes) byte-for-byte as stored, preserving the header/plaintext name/nonce/ciphertext/tag layout without decrypting, re-encrypting or omitting fields. Selection state is per connection and wiped on disconnect and service init.

Client flow: read `0xE103` index, write `0xE102` `[id, offset_lo, offset_hi, 0]`, read `0xE101` for each chunk, and repeat SELECT with the next absolute offset until an empty read marks EOF; use selector 0 to export metadata the same way. The link must be bonded and encrypted first. No local-password prompt is added and vault unlock state is unaffected.

#### Limitations and assumptions
- This feature does **not** enable flash encryption, NVS encryption or eFuse security changes. Names are plaintext metadata and reveal site/credential labels on an NVS dump; only password ciphertext is protected by vault encryption. An attacker with physical access to the flash can copy the NVS contents and attempt an offline guessing attack against the local password (PBKDF2 20,000 iterations is not hardware-bound).
- The lockout counter/time is RAM-only because the device has no reliable battery-backed wall clock; a reboot clears the lockout.
- A forgotten local password cannot be recovered: the wrapped vault key is intentionally unrecoverable. There is no reset UI in v1; erasing only the `pwvault` NVS namespace would remove the vault without touching unrelated NVS data.
- v1 provides Add, List, Input and Delete only. Setup happens on the first Add; changing the local password, renaming/editing records and import/export are out of scope.
- Limits: name 1–24 printable ASCII characters (0x20–0x7E, space allowed); password and local password 8–64 printable ASCII characters without spaces (0x21–0x7E). Manual entry can type the printable ASCII characters reachable from the keyboard menu's US keymap. Generated passwords are 16 characters by default, use only the checked character sets, and include at least one character from each checked set; the per-creation charset mask is not persisted as a global setting.
- Typing uses the existing HID report path and the currently selected Report Target; the host keyboard layout must match the typed characters. Output is verified only after local-password authentication and record decryption succeed. Readiness mirrors actual routing: USB requires `tud_ready()` for target USB or Broadcast, or the legacy USB fallback when BLE is disabled; BLE requires BLE enabled, `is_ble_ready()` and an active connected HID host (`ble_hid_host_connected()`, based on `esp_hidd_dev_connected()`) for target BLE or Broadcast. A disconnected BLE target with BLE enabled is not ready even if USB is ready. On the async output worker, USB endpoint wait/retry is bounded to 100 ms per report and aborts on USB loss/timeout; normal keyboard report waits remain unchanged. Mid-typing loss is caught by the bounded abort or a post-check; there is no per-report acknowledgement and an already accepted report is not retracted.

### Mouse Emulation

The firmware keeps the default three layers (**Layer 0**, **Layer 1**, **Layer 2**) with no dedicated mouse overlay or mode and no default mouse key bindings. Mouse emulation is available through ordinary remappable `KC_MS_*` keycodes that you can assign to any position on Layers 0–2 in layout JSON or the keymap editor.

- **Cursor movement:** `KC_MS_UP`, `KC_MS_DOWN`, `KC_MS_LEFT`, and `KC_MS_RIGHT` send relative mouse motion. Hold adjacent directions for diagonal movement. Holding a direction starts at ~1 px/report and accelerates to 20 px/report over roughly 0.5 s (50 repeats at a ~10 ms interval; this is approximate and follows the ~5 ms main-loop granularity); releasing stops immediately with a zero-motion report.
- **Buttons:** `KC_MS_BTN1`–`KC_MS_BTN5` press and release mouse buttons. Holding a button key keeps it pressed (drag); releasing sends the button-up report. `KC_MS_WH_UP`/`KC_MS_WH_DOWN`/`KC_MS_WH_LEFT`/`KC_MS_WH_RIGHT` send wheel and horizontal pan reports, and `KC_MS_ACCEL0`–`KC_MS_ACCEL2` select acceleration while held.
- **Transports:** mouse reports use HID Report ID 2 in both the USB composite HID descriptor and the BLE HID report map, and follow the existing report-target routing (USB, BLE, or Broadcast). Changing the report target, BLE active connection, or BLE broadcast mode releases held mouse state on the previously used route before switching; changing layers clears held mouse state and sends a zero report; BLE deinit clears local mouse state without posting to the tearing-down stack. Existing boot keyboard, 6KRO and NKRO reports and interfaces are unchanged.
- **Remapping:** mouse keys are normal remappable keycodes (`KC_MS_UP`, `KC_MS_DOWN`, `KC_MS_LEFT`, `KC_MS_RIGHT`, `KC_MS_BTN1`, `KC_MS_BTN2`, `KC_MS_BTN3`–`KC_MS_BTN5`, `KC_MS_WH_*`, `KC_MS_ACCEL0`–`KC_MS_ACCEL2`), shown as `BS MS_UP`, `BS MS_BTN1`, etc. in layout JSON and the keymap editor. No mouse keys are mapped by default; assign them to any position on Layers 0–2 as needed.

### BLE / iOS HID Compatibility

Issue #55 reports that iOS/iPadOS pairs/bonds with the keyboard over BLE but key reports are not delivered. The BLE HID transport had two HOGP compatibility gaps that may contribute to this behavior:

- It published three separate BLE report maps/HID services (keyboard, NKRO, mouse) instead of one composite HID service/report map consistent with the USB composite interface (keyboard Report ID 1, NKRO Report ID 5, mouse Report ID 2).
- In the ESP-IDF fork's `ble_hidd.c`, the HID service declaration is already registered `READ_ENCRYPTED` and input Report CCC writes are already registered `WRITE_ENCRYPTED`, but the remaining HID characteristic values (such as Report Map, Report, HID Information, Protocol Mode and boot reports), boot CCC and report reference/descriptor attributes use plaintext permissions.

The fix publishes one composite BLE report map, routes all BLE input reports through that single report-map index, and uses a linker wrapper (`ble_hid_security.c`) to upgrade the remaining HID characteristic-value, boot CCC and report reference/descriptor permissions to encrypted read/write before service registration. It does not modify ESP-IDF or the USB descriptors. Whether these HOGP gaps are the root cause of issue #55 remains a hypothesis pending validation on physical iOS/iPadOS hardware; pairing/bonding itself was already reported to work.

Host regression tests cover the single report map, BLE report routing, encrypted HID attribute permissions and the linker wrap wiring. **No physical iPhone/iPad validation has been performed in the environment where this fix was prepared.** Use this manual matrix before treating iOS/iPadOS support as verified:

| Area | Manual step | Expected | Result |
|------|-------------|----------|--------|
| Pair / bond | Fresh iPhone/iPad Bluetooth settings: select the keyboard and complete pairing | Device bonds and appears as connected | Not run (no iOS hardware available) |
| Basic keys | Type letters in Notes or a text field | Each key appears once, in order | Not run (no iOS hardware available) |
| Modifiers | Type Shift+letter; toggle Caps Lock; use Ctrl/Alt/GUI combinations supported by iOS | Modifier state matches the physical keys and releases cleanly | Not run (no iOS hardware available) |
| Editing keys | Press Enter, Space, Backspace and Tab | Expected editing action occurs | Not run (no iOS hardware available) |
| Release / no stuck keys | Hold and release several keys; disconnect while no key is held | No repeated or stuck keys remain after release | Not run (no iOS hardware available) |
| Mouse | Bind mouse movement/buttons, move the cursor, click and scroll | Pointer moves, buttons click, wheel/pan scrolls | Not run (no iOS hardware available) |
| NKRO | Toggle NKRO and press a multi-key chord | All chord keys are recognized | Not run (no iOS hardware available) |
| Reconnect | Power-cycle the keyboard, then reconnect from iOS Bluetooth settings | Bonded keyboard reconnects and types without re-pairing | Not run (no iOS hardware available) |
| Host regression | Repeat basic typing over BLE on Android/desktop; type over USB boot and composite interfaces | Existing Android/desktop BLE and USB behavior is unchanged | Not run (no hardware available) |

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
