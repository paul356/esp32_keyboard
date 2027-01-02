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
- Power-aware BLE: USB keeps BLE enabled; on battery, long idle (30 s) deinitializes BLE to save power even if a host is connected (active links drop as expected), and wake/activity re-initializes BLE with connectable advertising; unexpected disconnects/auth failures recover through a bounded exponential-backoff event-driven advertising FSM/sequencer (250 ms doubling to 30 s, retry cap continues at 30 s; separate retry/action timers and monotonic tokens); BLE is sleep-safe only at boot or after a clean, status-confirmed teardown; successful init/re-init requires a later clean deinit, and failed init/deinit cleanup keeps retry state and blocks light sleep until cleanup completes cleanly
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
├── Passwords
│   ├── Add Password
│   ├── Input Password
│   └── Delete Password
└── Security Key
    ├── Status
    ├── Enable / Disable
    └── Reset Credentials
```

The **Security Key** menu is currently a UI shell: FIDO/U2F/SSH backend integration is pending, so Status reports `State: Unsupported` / `Backend: Unavailable` and Enable / Disable and Reset Credentials never fake success until a FIDO backend is enabled. **PIN Settings** appears only when a future backend reports CTAP2 + clientPIN capability. SSH Register/SSH Login confirmation prompts show the action, the `App` prefix from the first 8 bytes of SHA-256(application), Enter/Esc controls and a 30 s timeout; Reset Credentials requires an explicit Enter confirmation with a 10 s timeout. After a prompt result, the brief result banner is dismissed by the next non-timeout menu event, which is consumed by that dismissal (keyboard-mode typing is unaffected); timeouts still pass through.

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

The **Passwords** menu keeps website passwords encrypted on the keyboard and types them into the active host after local authentication. Names are plaintext non-secret metadata (like `gopass list`) and are visible in the list without the local password; passwords stay encrypted and are never shown. Nothing is sent to the host until a password is explicitly unlocked and selected. Records are selected by plaintext name only; there is no numeric record identifier.

#### Menu flow
- **Add Password** — All password screens use the same graphical LVGL menu style sized for the 284x76 strip (compact 15 px title header with contextual status/page cue, content row cards/inset fields, real masked text fields, checkboxes and a compact Generate/Manual segmented control with focused highlight) rather than a text blob. There is no permanent footer hint; status/error/lockout feedback appears only contextually. While a lockout is active the header shows `Locked Ns` alone (never concatenated with an error). All single-field local-password prompts (Add/Delete unlock and Input/Picker local) show the pending error on a separate 14 px inline line beneath the field (never duplicated in the header; the header is blank when no lockout), so errors stay visible during and after lockout; screens without an inline line show the error in the header once lockout clears. Add opens its compact form first — `Name`, Generate/Manual segmented control, four charset checkboxes or a masked `Password` field, and `Length` — without prompting for the local password. Authentication is deferred to Enter/submit: an uninitialized vault shows the setup screen with both masked fields (`Local password` and `Confirm password`; Tab/Up/Down/Left/Right switches fields, Enter validates 8–64 printable ASCII characters without spaces and checks the match inline as `Match`/`Mismatch`/`Passwords do not match`, then setup creates the vault and finishes the pending Add); an initialized but locked visit shows the masked `Local password` field. Enter submits the password; Esc on either auth prompt returns to the form with non-secret choices intact and secret prompts wiped (the manual field stays masked). If the Password-menu visit is already unlocked, Enter writes without prompting.
  - The form uses real `lv_textarea` fields, checked/unchecked checkbox widgets and a compact Generate/Manual segmented control; label cells and inset input boxes are separate blocks with focus shown on the control itself. Enter submits the whole form and Escape discards the unsaved edit and returns to Passwords.
  - Name rules: 1–15 printable ASCII bytes after trimming leading/trailing spaces (internal spaces allowed); `meta` is reserved; uniqueness is trimmed ASCII case-insensitive. Invalid, reserved and duplicate names show inline errors (`Name 1-15 printable`, `Name meta is reserved`, `Name already exists`). Enter submits the form from any control (validating the name, then options/password, then unlocking or starting setup as needed).
  - Generate mode shows four checkboxes (`Upper`, `Lower`, `Digit`, `Symbol`), all checked for every new Add Password session. Attempting to clear the last checked set is rejected with `Keep at least one set`. Left/Right on the `Length` row adjusts the generated length between 8 and 64 (default 16); Left/Right on the mode row switches Generate/Manual, Left/Right (or Space) on a focused checkbox toggles it, and Enter submits the form. Up/Down (or the rotary encoder, clockwise = down / counter-clockwise = up) and Tab move focus across visible controls.
  - Generate creates a password of the selected length from the ESP32 CSPRNG (`esp_fill_random`) using only the checked character sets, guaranteeing at least one character from every checked set and filling the rest from their union before shuffling. Manual hides the charset/length controls, accepts 8–64 printable ASCII characters without spaces in a masked field, and keeps Generate settings remembered if you switch back.
  - The charset/length/mode controls apply only to the password being created: they are not stored in NVS, reset to all four sets / Generate / length 16 when Add Password is opened again, and there is no separate Character Sets settings menu item.
  - The record is stored directly under its trimmed plaintext name (no numeric identifier is assigned); the Done screen shows `Saved: <name>` and the header shows `Saved`; Enter opens a fresh form and Esc returns to Passwords. If NVS storage capacity is exhausted the screen shows `Vault storage full`.
- **Input Password** — Select a saved name from the highlighted three-row card list first (Up/Down/Left/Right or the encoder moves the highlight, Enter selects). An empty list shows `No saved passwords` (load failures keep their error) and does not prompt for the local password or output anything. If the Password-menu visit is not unlocked, the local-password step shows the selected name card and the masked `Local password` field on the same compact screen (Esc or empty Backspace cancels back to the list without output); if the visit is already unlocked from an earlier Password submenu, selecting the name decrypts and types directly without a prompt. A wrong password shows an inline error and applies the lockout policy; nothing is output. On success the password is decrypted and validated by the selected name; a missing record shows `Password not found`, a corrupt or ambiguous vault shows `Vault data corrupt`, and the selected HID report target's readiness is checked before typing, so an unready target shows `Target not ready` instead of "Typed". Typing runs on a dedicated output worker task while the driver loop keeps draining BLE/Broadcast report events; the screen shows `Typing <name> to host...`, ignores menu input while active, and then shows `Typed <name> to host` or `Typing <name> failed`. Enter opens a fresh selection list and Esc exits the screen; plaintext buffers are wiped after queuing, on error/lockout/cancel and on screen exit, while the visit unlock is reused until the Password menu is left.
- **Delete Password** — Delete opens the saved-name list first without any auth prompt. Select a name and confirm in the centered inset confirmation card (`Delete <name>?`); Enter confirms deletion and Escape or Backspace cancels the confirmation, and the local-password prompt (`Local password`) appears only if this Password-menu visit is not already unlocked. Enter submits the password, Backspace clears the field (empty Backspace cancels), and Esc on the auth prompt returns to the confirmation with the selected name preserved and no deletion. Only the record stored under that trimmed name key is erased. After a successful deletion the screen refreshes the select list, remains unlocked for the rest of the Password-menu visit, resets the selection safely and shows `Deleted <name>` in the header status (names longer than 7 characters are shown as the first 7 characters plus `..` to fit the compact header) so multiple records can be deleted sequentially without re-entering the local password. Deleting the last record shows `No saved passwords` together with the deletion status. Delete failures are shown inline.
- **Password-menu visit session** — Entering the Password menu (or the direct picker) starts locked. Browsing lists/forms and moving between Password submenus or back to the Passwords submenu never locks or re-prompts; the first operation that needs the vault key unlocks and all subsequent Add/Delete/Input operations in that visit reuse it. Leaving the Password menu for the Main Menu or keyboard mode, the 5-second inactivity timeout, or an explicit lock ends the visit, clears secrets and locks the vault; re-entering prompts again on the next vault operation.
- **Esc** discards an unsaved Add form edit, cancels the delete confirmation, or cancels an inner auth/setup prompt back to its form/confirmation first; otherwise it navigates up (a submenu to the Passwords submenu keeps visit auth) and wipes secrets. The normal 5-second menu timeout returns to the input info screen, wipes secrets and locks the vault. While the menu is active, keyboard text entry is consumed by the menu and is never forwarded to the host; password and local-password fields are always shown masked, rendered by LVGL password mode as `LV_SYMBOL_BULLET` glyphs for the masked placeholder characters (capped at 28 by the field buffer; focus is shown by the control border/highlight, with no extra masked caret).

#### Direct input function key (`FT input_password`)

The built-in `input_password` function key starts the password-output flow directly from normal typing, without opening the menu or using the rotary encoder. On the default keymap, Layer 2 row 0 columns 0–2 and 4 (the `Esc`, `1`, `2`, `4` key positions, activated with **Fn(2)** = `MO(2)` to the right of Space) are `FT intro`, `FT info`, `FT hotspot`, and `FT input_password`. In particular **Fn(2)+4** triggers `input_password`. Like other function keys, `FT input_password` is a normal remappable keycode in layout JSON and the keymap editor. Changing the default map only affects fresh/default layouts: stored NVS layouts are not overwritten, so existing layouts can remap `FT input_password` or use **Restore** / `nvs_reset_layouts()` to restore defaults.

- **Trigger:** pressing `FT input_password` is consumed by the firmware and sends no character or HID report to the host; it opens the password picker screen on the LCD even if the menu is inactive.
- **Picker:** stored records are shown by plaintext name in canonical ascending order (ASCII case-insensitive, case preserved; up to three row cards fit the 284x76 panel, with a compact page/position cue in the header when there are more rows). Up/Down/Left/Right (or the encoder) moves the highlighted selection with wrap-around; Enter selects the highlighted name; Esc cancels back to normal typing and wipes secrets. Picker key events refresh the menu inactivity timer, and the normal 5-second inactivity timeout also returns to keyboard mode and wipes secrets. If no records are saved, the screen shows an explicit empty state; Esc or the inactivity timeout exits, no local-password prompt is shown and nothing is output.
- **Local password:** after confirming a name, if the vault is locked the selected name is shown on a compact card with the masked `Local password` field on the same screen; the name is not typed again. Validation, wrong-password errors, the RAM-only fixed 60 s lockout policy and `Locked Ns` display match the menu flow. Once unlocked, the rest of this picker visit reuses the session auth without re-prompting; Esc/timeout exits and locks. Esc on the local prompt cancels back to the list and wipes sensitive RAM.
- **Output:** after successful verification the existing report-target readiness check and asynchronous output worker are used unchanged: the decrypted password is typed only to the current Report Target (never auto-switched), the screen shows `Typing <name> to host...`, menu keys are ignored while typing is active, and completion shows `Typed <name> to host` or `Typing <name> failed`. Plaintext buffers are wiped after queuing, on error/lockout/cancel and on screen exit. After completion Enter opens a fresh picker and Esc returns to normal typing.
- **No encoder required:** the full picker flow works with only the normal keyboard navigation keys (`Up`/`Down`, `Enter`, `Esc`, and character keys for the local password). The rotary encoder still works for compatibility but is not required.
- **Vs. the menu `Input Password` entry:** both entry points use the same plaintext-name list and local-password flow. `Passwords -> Input Password` is reached through the LCD menu; `FT input_password` opens the same picker directly from normal typing. Both share the same verification, lockout and output path.

#### Crypto and storage model
- All vault data lives in the dedicated NVS namespace `pwvault`. Vault metadata lives under the reserved key `meta`; **every password record is stored directly under the NVS key equal to its trimmed plaintext name** (1–15 printable ASCII bytes, case preserved, internal spaces significant, leading/trailing spaces trimmed). There are no `rNN` record keys, no sidecar/index keys and no numeric identifier stored in records. Names are compared case-insensitively for canonical uniqueness; `meta` is reserved case-insensitively and rejected. No plaintext password or local password is ever written to NVS; password names are deliberately stored as plaintext metadata.
- **Legacy compatibility:** old `rNN`-keyed records and old v2 blobs are not migrated, listed, backed up, selected, decrypted, deleted or counted. Enumeration parses blobs from `pwvault`, skips `meta`, requires a structurally valid v3 record whose stored plaintext name bytes exactly equal the NVS key, and ignores anything else. A legitimate record whose name happens to look like `r01` is stored under key `r01` with stored name `r01` as a v3 blob and is therefore valid; a legacy v2 blob already occupying an exact target key is left untouched and prevents overwriting that name (`DUPLICATE_NAME`). Old `rNN` records are left untouched and never cleaned up.
- **Integrity:** a structurally valid v3 blob stored under a non-reserved key whose stored name differs from the key, or two distinct keys whose stored names are equal case-insensitively, makes list/count/exists/get/decrypt/delete/manage/add/setup and backup paths fail closed with `CORRUPT` (admin mutations return `INTERNAL` before any write/erase and SETUP fails before writing metadata). No command repairs, overwrites or erases records or metadata from that state. v2/legacy records and structurally invalid/truncated blobs are ignored rather than treated as corruption.
- **Metadata** contains a random 16-byte salt, a PBKDF2 iteration count (20,000 by default), and a random 32-byte vault key wrapped with AES-256-GCM. The key-encryption key is derived from the local password with PBKDF2-HMAC-SHA256; a wrong local password fails the GCM authentication of the wrapped key.
- **Records (format v3)** have the layout `[magic 'P' 'R'][version=3][name_len][name bytes][12-byte nonce][ciphertext][16-byte tag]`. `name_len` is 1–15; the fixed header is 4 bytes, the name starts at offset 4, and a valid blob is 41–111 bytes (8–64 password bytes). The AAD is exactly the header plus name bytes, offset range `[0 .. 4 + name_len - 1]` (4–19 bytes). The stored name is plaintext metadata and only the password bytes are encrypted; the vault key and a fresh random 12-byte nonce per save are used for AES-256-GCM. A rename/replace re-encrypts with a fresh nonce and AAD bound to the new name. Stored blobs contain only the header, name, nonce, ciphertext and tag; existing plaintext passwords are never returned to the companion app and the old v2 version byte is rejected.
- All random bytes (salt, vault key, record nonces and generated passwords) come from `esp_fill_random`; there is no ECB mode, static IV or plaintext fallback. The encryption uses ESP-IDF's mbedTLS (PBKDF2-HMAC-SHA256 and AES-256-GCM).
- **Lockout (v1)** — After 5 consecutive failed local-password attempts, local-password entry is locked for 60 seconds. Every further failed attempt after expiry is also locked for 60 seconds (fixed 60-second cap; the duration does not grow with further failures). A successful unlock resets the failure counter and lock. Attempts while locked are rejected without running PBKDF2/decryption. Lockout state and the failure counter are kept in RAM only and a reboot clears the lockout; persistence (NVS/RTC) is not implemented and would need a separate decision. BLE vault administration shares this exact PBKDF2/lockout state with the on-device menu; malformed admin frames and reserved names never invoke PBKDF2 or increment failures.
- Records and metadata persist in NVS across reboots. Listing and backup reads expose plaintext names while locked; password decrypt and delete require an unlocked vault. Password decryption authenticates the full header and name as GCM AAD and fails closed on name/header tamper. Metadata setup, record add and record rename/replace (`pm_vault_setup`, `pm_vault_add`, `pm_vault_manage_update`) map NVS `ESP_ERR_NVS_NOT_ENOUGH_SPACE` to `FULL`; other NVS write failures remain `STORAGE`/`INTERNAL`. `FULL` means storage capacity is exhausted, not a record-count limit (more than 99 records are allowed when storage has space).

#### BLE encrypted vault backup (read-only GATT 0xE101–0xE102)

The existing layout service UUID `0x181C` exposes a read-only encrypted backup interface over a bonded, encrypted BLE link. These characteristics use encrypted-link permissions only (`ESP_GATT_PERM_READ_ENCRYPTED` / `ESP_GATT_PERM_WRITE_ENCRYPTED`); there is no unencrypted/bondless access. The interface exposes only raw NVS ciphertext blobs and a virtual name list; it never exposes plaintext passwords, the local password, the derived KEK or the unwrapped vault key, never decrypts, never unlocks or changes unlock/lockout state, and performs no NVS writes (no restore/delete/import). Only the two backup characteristics below are exposed.

- `0xE102` **backup select** (write-only): selects which blob a connection will read through `0xE101`. The frame is 4–19 bytes: `[kind, offset_lo, offset_hi, name_len, name bytes...]`. `kind` is `0` = raw metadata blob, `1` = virtual name list, `2` = one raw record blob. `offset` is an absolute little-endian 16-bit byte offset into the selected blob. `kind` 0 and 1 require exactly 4 bytes with `name_len = 0`. `kind` 2 requires `name_len` 1–15, exactly `4 + name_len` bytes, a trimmed printable-ASCII name that is not the reserved `meta`; an invalid/incomplete name is invalid. The complete frame is validated before selection; the resolved record is validated and snapped in SELECT, and `offset` beyond the selected blob length fails closed. Malformed length/kind/name, absent or corrupt metadata/record, a key/name-binding or duplicate-canonical corruption, or out-of-range offset clears any previous selection. Selection state is cached per BLE connection, wiped on disconnect and service init, and write responses are always sent; after a failed select the next data read is empty.
- `0xE101` **backup data** (read-only): returns at most one ATT-safe chunk of the selected blob at the selected offset: `min(remaining, 512, MTU - 1)` bytes (default MTU 23 → 22 bytes). Reads do not auto-advance or change the selection; the client writes a new SELECT with the next absolute offset before each DATA read. An offset at or past the end of the blob returns an empty response, and offsets never read beyond the blob. A read request with a non-zero ATT read offset returns an empty response (manual select+chunk protocol). Reading without a valid selection returns empty.
- Kind 0 returns the raw NVS metadata blob (`PM_META_BLOB_LEN`, 84 bytes). Kind 1 returns a virtual, never-persisted name list: the concatenation of `[name_len][name bytes]` entries for all valid records, sorted in canonical ASCII-case-insensitive order (case preserved); it is empty when there are no records. A kind-1 SELECT validates metadata once and builds this snapshot from one NVS scan/sort (work bounded by the vault's stored capacity); the per-connection session holds the snapshot so subsequent E101 chunk reads do not rescan NVS, while each re-SELECT rebuilds it per protocol. Kind 2 returns the raw NVS record blob (format v3, at most `PM_RECORD_BLOB_MAX`, 111 bytes for a 15-byte name) byte-for-byte as stored, preserving header/plaintext name/nonce/ciphertext/tag without decrypting, re-encrypting or omitting fields. All kinds require valid initialized metadata (`NOT_INITIALIZED`/`CORRUPT` otherwise); legacy/v2 or malformed records are excluded from the name list and cannot be selected; a kind-2 name resolves canonically against valid name-keyed records (`NOT_FOUND` if absent, `CORRUPT` for key/name mismatch or duplicate canonical names).

Client flow: write `0xE102` with `kind` 0/1/2 and offset 0, read `0xE101` for each chunk, and repeat SELECT with the next absolute offset until an empty read marks EOF. Use kind 0 for metadata, kind 1 for the sorted name list, and kind 2 with the desired name for one raw record. The link must be bonded and encrypted first. No local-password prompt is added and vault unlock state is unaffected.

#### BLE vault management (authenticated GATT 0xE104/0xE105)

Two more encrypted-only characteristics on service `0x181C` let the companion app manage the vault by **plaintext name**: first-time setup, add, edit (rename and/or replace password) and delete. They never expose existing plaintext passwords, never type to the host, and have no input/typing opcode; Report Target is never touched. On-device Input Password and the LCD menus remain name-based and unchanged.

- `0xE104` **admin command** (write-only, `ESP_GATT_PERM_WRITE_ENCRYPTED`, property WRITE): one complete binary frame per write, max 168 bytes, 10-byte header, little-endian single-byte fields. Prepared writes and reads are rejected; the command executes synchronously and its final 8-byte result is stored before the write response (no polling/flash of results).
- `0xE105` **admin result** (read-only, `ESP_GATT_PERM_READ_ENCRYPTED`, property READ): latest 8-byte result; initially all zero; non-zero ATT read offset returns empty; writes and prepared writes are rejected.

Command frame: `[version=1, opcode, flags, mode, charset_mask, gen_len, local_len, target_name_len, new_name_len, secret_len]` followed by `local`, `target_name`, `new_name`, `secret` in that order (exact length `10 + sum lengths`).
- Opcodes: `1=SETUP`, `2=ADD`, `3=UPDATE`, `4=DELETE`. Any other value (including 5/input/typing) is rejected with `INVALID_ARG`.
- `flags` (UPDATE only): bit0 = change name, bit1 = replace password; at least one bit must be set; 0 for all other opcodes.
- `mode` (ADD, or UPDATE when replacing password): 0 = generate (default length 16; app supplies `gen_len` 8–64 and nonzero `charset_mask` subset of bits 0..3 = uppercase/lowercase/digits/symbols as in #49; each enabled class appears at least once), 1 = manual (`secret_len` 8–64, printable ASCII no spaces; `gen_len`/`charset_mask` must be 0); 0 otherwise.
- `local`: SETUP new local password; other opcodes existing local password for authentication. 8–64 printable ASCII bytes, no spaces.
- Names: `target_name` only for UPDATE/DELETE; `new_name` only for ADD or UPDATE bit0. Raw frame bytes are trimmed of leading/trailing ASCII spaces, must be 1–15 printable ASCII bytes after trim, and must not be `meta` (case-insensitive, `RESERVED_NAME`). Canonical uniqueness is ASCII case-insensitive; updating a record's own canonical name is allowed (including case-only key moves and same-name rewrites).
- SETUP works only on an uninitialized vault and creates metadata/key with the same semantics as on-device setup, then leaves the vault locked. SETUP and authenticated ADD/UPDATE/DELETE validate canonical-name/key-binding integrity before mutation: a valid v3 blob whose stored name differs from its key, or two keys whose stored names collide case-insensitively, makes SETUP fail with `INTERNAL` before writing metadata and makes ADD/UPDATE/DELETE fail with `INTERNAL` before target lookup, duplicate checks, decryption/encryption or writes, so corrupt state is never repaired, overwritten or erased by an admin command. ADD authenticates first and stores the encrypted record directly under the trimmed name key with a fresh nonce/AAD; no identifier is returned. UPDATE authenticates first, requires the target to resolve to exactly one valid name-keyed record, validates duplicates before any write, and preserves fields not changed; rename writes and verifies the new key before erasing the old one (failure rolls back the new key and keeps the old record; erase-old failure rolls back the new key only when `kv_exists(old)` deterministically reports present `> 0`; if it reports absent `0` or probe error `< 0`, the verified new copy is kept to avoid data loss and the command returns `INTERNAL`), and a rename-only update decrypts the old password internally only to re-encrypt it under the new AAD. DELETE authenticates first and erases the trimmed-name key. Existing plaintext passwords are never returned or logged. All admin operations preserve the LCD vault lock state: a locked vault stays locked; an already-unlocked LCD session is not corrupted.

Result frame (8 bytes): `[version=1, opcode echo, status, 0, lockout_remaining_s_lo, lockout_remaining_s_hi, 0, 0]`. Status values: `0=OK`, `1=INVALID_ARG`, `2=BAD_AUTH`, `3=LOCKED`, `4=NOT_FOUND`, `5=FULL (vault storage capacity full)`, `6=NOT_INITIALIZED`, `7=ALREADY_INITIALIZED`, `8=BUSY`, `9=INTERNAL`, `10=DUPLICATE_NAME`, `11=RESERVED_NAME`. `lockout_remaining_s` is the current shared lockout remaining time (uint16 LE, clamped to 60).

Validation/status precedence: malformed frame/length/fields/local-password/name format (`INVALID_ARG`) → reserved canonical name (`RESERVED_NAME`) → vault state (`ALREADY_INITIALIZED` / `NOT_INITIALIZED`) → concurrent admin command (`BUSY`) → active shared lockout (`LOCKED`, no PBKDF2) → shared PBKDF2 authentication/lockout (`BAD_AUTH` with remaining seconds reported, including the threshold-crossing fifth failure; subsequent commands return `LOCKED`) → vault integrity check (key/name-binding mismatch or duplicate canonical names across valid records → `INTERNAL`, with SETUP rejected before metadata write and authenticated ADD/UPDATE/DELETE rejected before target lookup, semantic duplicate checks or any mutation) → semantic checks (target resolution, duplicate name, FULL storage) → atomic execution. Malformed frames and reserved names never invoke PBKDF2 and never increment lockout failures. Storage/crypto/corruption failures map to `INTERNAL`; buffer/frame/name/password format failures map to `INVALID_ARG`.

Security/concurrency boundaries: the management path uses the same PBKDF2 and RAM-only lockout state as on-device unlock/setup, holds a facade mutex shared with LCD operations, and rejects a second concurrent admin command with `BUSY`; it never bypasses lockout, never returns a saved plaintext password, never decrypts/prints secrets, never writes an `rNN` key, and never logs frames or secrets. `password_manager_admin_*` stores the latest 8-byte result and clears temporary buffers. Corrupt key/name-binding or duplicate-canonical states fail closed for management mutations: no admin command repairs, overwrites or erases records or metadata from that state. Note that the app can set a new password and receive a generated one only through its own local input/generation flow; firmware never sends existing plaintext passwords over BLE.

#### Limitations and assumptions
- This feature does **not** enable flash encryption, NVS encryption or eFuse security changes. Names are plaintext metadata and reveal site/credential labels on an NVS dump; only password ciphertext is protected by vault encryption. An attacker with physical access to the flash can copy the NVS contents and attempt an offline guessing attack against the local password (PBKDF2 20,000 iterations is not hardware-bound).
- The lockout counter/time is RAM-only because the device has no reliable battery-backed wall clock; a reboot clears the lockout. Persistence (NVS/RTC) is not implemented and would need a separate design decision.
- A forgotten local password cannot be recovered: the wrapped vault key is intentionally unrecoverable. There is no reset UI in v1; erasing only the `pwvault` NVS namespace would remove the vault without touching unrelated NVS data.
- On-device menus provide Add, Input and Delete only, including configurable generated-password length 8–64 (default 16); BLE administration adds first-time setup, add, edit (rename/replace password) and delete by name. Changing the local password, restore/import, revealing existing plaintext passwords, App-triggered typing/Input Password, automatic Report Target switching and migration/cleanup of legacy `rNN`/v2 records remain out of scope.
- Limits: name 1–15 printable ASCII bytes after trimming leading/trailing spaces (internal spaces allowed, `meta` reserved); password and local password 8–64 printable ASCII characters without spaces (0x21–0x7E). Manual entry can type the printable ASCII characters reachable from the keyboard menu's US keymap. On-device and BLE admin generation accept length 8–64 (default 16) and the #49 charset mask, always guaranteeing at least one character from each enabled set; the per-request charset/length is not persisted as a global setting. Record count is bounded only by NVS capacity (not a fixed count); NVS `ESP_ERR_NVS_NOT_ENOUGH_SPACE` surfaces as `FULL` on metadata setup and record add/update (other NVS write failures remain `STORAGE`/`INTERNAL`).
- BLE admin security model: encrypted-link permissions protect the transport, local-password auth uses the existing PBKDF2/shared lockout, and only raw meta/records, the sorted name list or the 8-byte status are exposed. Names remain plaintext metadata; the companion can rename/delete/change passwords but cannot read back an existing stored password or trigger typing. There is no migration or cleanup of old `rNN`/v2 records, so legacy records remain in NVS untouched (and invisible to all new paths).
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

**Flash layout migration:** Firmware now targets 8 MB flash with two 0x3f0000 OTA app slots (`ota_0` at `0x10000`, `ota_1` at `0x400000`). Existing keyboards flashed with the old 4 MB layout (`ota_1` at `0x200000`) must perform a full/USB re-flash of the new partition table and firmware (`idf.py flash` with BOOT held low); an OTA-only update from the old layout is not sufficient. The `nvs`, `otadata` and `phy_init` offsets are unchanged, so existing NVS data stays at its current address. After the full re-flash, dual-OTA updates work on the 8 MB layout.

### License
tmk_core and quantum are licensed under GPL-2.0 or latter. The new code is licensed under GPL-3.0 and latter. Please refer to each file for adopted licenses.
