# FIDO2/U2F SSH Security Key Design (ADR)

- **Status:** Proposed
- **Date:** 2027-01-02
- **Issue / card:** #97 / t_84533e16
- **Target hardware:** ESP32-S3 keyboard (8 MB flash, dual OTA, 284x76 LCD, no PSRAM)
- **Scope:** Design/ADR only. No firmware, configuration, UI, or test changes are made by this issue.
- **Decision owners:** Keyboard firmware maintainers; security/provisioning review required before production claims.

## 1. ADR Header, Context, Decision, and Consequences

### 1.1 Context (verified repository facts)

The keyboard is an ESP32-S3 USB composite HID device with two HID interfaces today:

- `components/hid_desc/include/hid_desc.h:26-40` defines `ESP32S3_EPSIZE=16`, `ITF_NUM_BOOT_KB=0`, `ITF_NUM_COMPOSITE=1`, and `ITF_NUM_TOTAL=2`.
- `components/hid_desc/hid_desc.c:39-40` sets `TUSB_DESC_TOTAL_LEN = TUD_CONFIG_DESC_LEN + TUD_HID_DESC_LEN * 2`.
- `components/hid_desc/hid_desc.c:121-141` defines:
  - `desc_boot_report` (boot keyboard report descriptor, no report ID) for interface 0;
  - `desc_hid_report` (keyboard report ID 1, NKRO report ID 5, mouse report ID 2) for interface 1;
  - `descriptor_hid_default` with config descriptor, boot HID descriptor on `0x83` (`EPNUM_HID1=0x3`, 16-byte IN, interval 10), and composite HID descriptor on `0x84` (`EPNUM_HID2=0x4`, 16-byte IN, interval 10).
- `components/hid_desc/hid_desc.c:192-205` installs TinyUSB with the custom configuration descriptor; `main/mk32_main.c:276` enables USB HID early in boot.
- `components/tmk_core/common/esp32s3/keyboard_report.c:181-229` routes boot keyboard reports to interface 0 with report ID 0, NKRO to interface 1 with report ID 5, and 6KRO keyboard to interface 1 with report ID 1; mouse reports go to interface 1 with report ID 2 (`keyboard_report.c:135-157`).
- `components/hid_desc/hid_desc.c:217-271` implements the TinyUSB HID callbacks. `tud_hid_set_report_cb` currently treats any output report with `report_id == 0` as keyboard LED data; `tud_hid_set_protocol_cb` updates the global `keyboard_protocol` for every instance.
- `sdkconfig:2587-2621` shows TinyUSB full-speed device mode, DMA mode, task priority 5, stack 4096, default Espressif VID/PID strings (`Espressif Systems`, `Espressif Device`, `123456`), and `sdkconfig:2655` sets `CONFIG_TINYUSB_HID_COUNT=2`.
- `tests/check_static.py:3403` pins `CONFIG_TINYUSB_HID_COUNT=2` in `sdkconfig`, and `tests/check_static.py:3410-3460` pins the current partition table.

The repository has no FIDO/U2F/CTAP implementation today. The password manager stores encrypted password records in NVS namespace `pwvault` (`components/password_manager/include/password_vault.h:30-33`), uses AES-256-GCM with mbedTLS (`components/password_manager/password_crypto_mbedtls.c:191-246`), and explicitly does **not** enable flash encryption, NVS encryption, or eFuse security (`README.md:172-178`). SSH private keys must not use the password-manager “type secret to host” path.

Current security state in `sdkconfig` is development-grade:

| Feature | Current repository state | Source |
|---|---|---|
| Secure Boot | Disabled (`# CONFIG_SECURE_BOOT is not set`); v2 RSA supported/preferred | `sdkconfig:461-466` |
| Flash Encryption | Disabled (`# CONFIG_SECURE_FLASH_ENC_ENABLED is not set`, `# CONFIG_FLASH_ENCRYPTION_ENABLED is not set`) | `sdkconfig:465`, `sdkconfig:3127` |
| NVS Encryption | Disabled (`# CONFIG_NVS_ENCRYPTION is not set`) | `sdkconfig:2305` |
| eFuse virtual | Disabled (`# CONFIG_EFUSE_VIRTUAL is not set`) | `sdkconfig:1136` |
| USB Serial/JTAG | Enabled (`CONFIG_USJ_ENABLE_USB_SERIAL_JTAG=y`) | `sdkconfig:1290` |
| UART console | UART0 enabled at 115200 | `sdkconfig:1619-1629` |
| ROM download mode | Enabled (`CONFIG_SECURE_ROM_DL_MODE_ENABLED=y`) | `sdkconfig:466` |
| mbedTLS crypto | AES/SHA hardware enabled; GCM, ECDSA, P-256, deterministic ECDSA enabled; hardware MPI and ATCA hooks disabled; PEM write and X.509 CRL/CSR parse enabled; X.509 CRT create/write is compile-time enabled by the ESP-IDF port config (no sdkconfig toggle) | `sdkconfig:2172-2184`, `sdkconfig:2225`, `sdkconfig:2235-2237`, `sdkconfig:2245`, `sdkconfig:2249` |
| PSRAM | Disabled (`# CONFIG_SPIRAM is not set`) | `sdkconfig:1535` |
| Partition layout | `nvs` 0x9000/0x4000 (16 KiB), `otadata` 0xD000/0x2000, `phy_init` 0xF000/0x1000, `ota_0` 0x10000/0x3f0000, `ota_1` 0x400000/0x3f0000; no `nvs_keys` partition | `partitions.csv:1-8` |
| OTA flow | Web upload writes `esp_ota_begin/write/end/set_boot_partition`; no app-level signature check in that handler; Secure Boot would enforce image authenticity | `components/web/keymap_server.c:241-315` |
| Boot rollback | `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE` and `CONFIG_APP_ROLLBACK_ENABLE` not set | `sdkconfig:450`, `sdkconfig:3126` |

### 1.2 Decision

Adopt a phased, USB-only FIDO security-key design:

1. **Phase 1:** Add a third HID interface (interface 2) with FIDO Usage Page `0xF1D0` / Usage `0x01`, 64-byte interrupt OUT and IN endpoints, and implement USB HID CTAPHID transport plus U2F/CTAP1 `register`, `authenticate`, and `version` for OpenSSH `ecdsa-sk`, with a per-device self-signed attestation certificate.
2. **Phase 2:** Add CTAP2 (`CTAPHID_CBOR`), `hmac-secret`, `ed25519-sk` support where the host and authenticator support it, optional PIN/UV (clientPIN with local device PIN entry), and resident keys only if the NVS/partition tradeoff is accepted.
3. **Security model:** Credentials are generated on the ESP32-S3; private keys never leave the device. Phase 1 uses non-resident, AES-256-GCM-wrapped P-256 private keys as opaque U2F key handles, plus a per-device P-256 attestation key and self-signed X.509 certificate generated on-device at first initialization. A global monotonic signature counter uses NVS-persisted exclusive upper bounds (reserved windows). User presence is confirmed physically on the device LCD/Enter/Esc UI.
4. **Hardening requirement:** A credible deployment must enable Secure Boot v2, Flash Encryption (release mode), NVS encryption, eFuse key read protection, and JTAG/USB-JTAG/download-mode lockdown after provisioning. The current repository does not enable these; the design explicitly distinguishes prototype development builds from hardened builds.
5. **Product claim:** ESP32-S3-only can be a prototype or personal-use SSH security key after hardening, but it is **not** equivalent to a certified UKey, hardware vault, or FIDO-certified authenticator. Production-grade UKey claims require a certified secure element, a provisioning ceremony, and certification/tamper-resistance work.

### 1.3 Consequences

Positive:

- OpenSSH `ecdsa-sk` works over standard USB HID without browser WebAuthn or BLE.
- Non-resident U2F credentials require no per-key NVS storage; Phase 1 NVS holds only device metadata, master key material, the global counter, the wrapped per-device attestation key, and its self-signed certificate (about 1 KiB of NVS entry capacity; see Section 4.5).
- The existing boot keyboard, composite NKRO/mouse interface, report IDs, and boot protocol remain unchanged.
- Phase 2 can build on the same CTAPHID transport and UI without redesigning USB descriptors.

Negative / costs:

- Adding a third HID interface requires `CONFIG_TINYUSB_HID_COUNT=3` and updates the static check that currently pins 2 (`tests/check_static.py:3403`).
- The device remains vulnerable to physical/fault attacks and flash/NVS readout unless the hardening features above are provisioned; ESP32-S3 has no dedicated secure element.
- NVS is only 16 KiB today and shared with password vault, keymaps, BLE bonds, and WiFi configuration. Phase 2 resident keys will likely require a partition-layout change and full reflash.
- NVS encryption via the flash-encryption key-partition scheme requires a 4 KiB `nvs_keys` partition that does not exist in `partitions.csv`; the HMAC-based NVS scheme avoids that partition but requires an eFuse HMAC key and provisioning.

### 1.4 Alternatives considered (summary; details in Section 8)

- **Type a private key as text (rejected):** violates “private key never leaves device”, exposes keys to host/keyloggers, and has no user-presence or counter semantics.
- **BLE FIDO2 (out of scope):** OpenSSH desktop SK providers are primarily USB HID/libfido2; BLE HID FIDO would add a separate transport and security surface.
- **External secure element now (deferred to production decision):** stronger key protection and tamper resistance, but adds BOM, driver, provisioning, and certification work; compared in Section 4.8.
- **Resident credentials in Phase 1 (rejected):** increases NVS requirements and scope; Phase 1 uses wrapped non-resident handles.

---

## 2. Scope and Phases

### 2.1 Phase 1 — USB HID + U2F/CTAP1 (`ecdsa-sk`)

**In scope:**

- Third HID interface with FIDO Usage Page `0xF1D0` / Usage `0x01`.
- CTAPHID framing over 64-byte interrupt IN/OUT reports: `INIT`, `PING`, `MSG`, `ERROR`, `KEEPALIVE` (and safe handling of unsupported commands).
- U2F/CTAP1 APDU processing: `VERSION`, `REGISTER`, `AUTHENTICATE` for P-256 (`ecdsa-sk`).
- Non-resident credential key handles wrapped with device master key using authenticated encryption.
- On-device per-device P-256 attestation key and self-signed X.509 v3 certificate (DER), stored in the encrypted `fido` namespace and returned by U2F `REGISTER`; no certificate chain.
- Global monotonic signature counter in NVS using persisted exclusive upper bounds, safe across reboots and power loss.
- Physical user-presence confirmation on the 284x76 LCD via Enter/Esc, with 30 s timeout.
- Menu entries for status, enable/disable, reset credentials; no PIN/UV in Phase 1.
- Hardening design for Secure Boot v2, Flash Encryption, NVS encryption, eFuse/JTAG/download-mode policy, provisioning, OTA interaction, and factory reset.
- Host test matrix for Linux/macOS/Windows where OpenSSH SK support is available.

**Explicitly not promised in Phase 1:**

- Browser WebAuthn or CTAP2 CBOR support.
- `ed25519-sk` or `hmac-secret` (Phase 2).
- Resident credentials.
- PIN/UV or clientPIN.
- Attestation certificate chains or FIDO Alliance certification.
- FIDO2/WebAuthn conformance or “UKey/safe/vault” product claims.
- BLE FIDO2.
- Private key export, backup, display, or typing.

**Phase 1 entry/exit criteria:**

- **Entry:** Design approved; USB descriptor/endpoint allocation accepted; NVS/security provisioning decision accepted (prototype vs hardened build); no unresolved blocker on key-handle format or counter policy.
- **Exit / acceptance gate:**
  1. USB descriptor checks pass on Linux, macOS, and Windows (interface count 3, total length 91, FIDO interface usage page `0xF1D0`, 64-byte endpoints, existing keyboard/NKRO/mouse unchanged).
  2. CTAPHID `INIT`, `PING`, `MSG` fragmentation, error handling, and channel timeout pass against a host test harness and `libfido2`/OpenSSH.
  3. U2F `REGISTER`/`AUTHENTICATE` pass test vectors and OpenSSH `ssh-keygen -t ecdsa-sk` + `ssh -i` + `ssh-add` on at least Linux and macOS with named OpenSSH versions; the returned attestation certificate DER parses as X.509 and verifies as self-signed with the per-device attestation key.
  4. Key-handle tamper, appId mismatch, counter monotonicity/persistence, user-presence timeout/cancel, and NVS write-failure tests pass.
  5. Existing boot keyboard, 6KRO/NKRO, mouse, boot protocol, suspend/resume, and hot-plug regressions pass.
  6. Hardened build enforces Secure Boot v2 + Flash Encryption + NVS encryption and rejects unsigned/plaintext debug paths as specified in Section 4.
  7. Manual evidence is recorded with logs/screenshots; no fake E2E results.

### 2.2 Phase 2 — CTAP2, `hmac-secret`, `ed25519-sk`, optional PIN/UV

**In scope:**

- `CTAPHID_CBOR` (0x90) transport and CTAP2 CBOR command parsing.
- CTAP2 `authenticatorMakeCredential` and `authenticatorGetAssertion` with ES256 and EdDSA where supported.
- `hmac-secret` extension and `ed25519-sk` OpenSSH support (subject to OpenSSH/libfido2/authenticator support validation).
- Optional `clientPIN` (PIN/UV auth protocol), local masked PIN entry on the device, retry counter and lockout policy.
- Resident keys only after NVS capacity/partition decision; otherwise explicitly remain non-resident.
- Expanded UI: PIN settings, PIN entry, CTAP2 confirmation prompts, resident-key status.

**Phase 2 entry/exit criteria:**

- **Entry:** Phase 1 exit met; NVS resize or dedicated FIDO partition decision made; PIN/UV policy and retry/lockout policy approved; EdDSA support decision made (on-chip vs secure element).
- **Exit / acceptance gate:**
  1. CTAP2 `makeCredential`/`getAssertion` vectors pass; `hmac-secret` and `ed25519-sk` verified with named OpenSSH/libfido2 versions.
  2. PIN/UV protocol, retry counter, lockout, and local masked PIN entry tests pass.
  3. Resident-key storage (if enabled) survives reboot/power loss and NVS capacity tests.
  4. Full OpenSSH Phase 2 matrix and security tests pass with recorded evidence.

### 2.3 Out of scope (both phases unless separately approved)

- BLE FIDO2/CTAP over BLE.
- Complete FIDO2/WebAuthn certification or browser WebAuthn conformance.
- Attestation certificate chains, batch attestation, or FIDO metadata service.
- FIDO Alliance certification, CC/EAL certification, or tamper-proof enclosure claims.
- Private key export, backup, recovery, or “type key to host”.
- Secure element production integration (evaluated in Section 4.8; not implemented by this ADR).
- General-purpose password-manager changes or OTA redesign.

---

## 3. USB Composite Architecture

### 3.1 Current descriptor facts and TinyUSB macro math

From upstream TinyUSB 0.21.0 headers (the project manifest requests `espressif/esp_tinyusb: ^1.4.4`; the Espressif component package `espressif__tinyusb_0.21.0~6` carries extra MCU ports/patches that shift some line numbers, so implementation must verify macro semantics in the resolved package):

- `TUD_CONFIG_DESC_LEN = 9` (`src/device/usbd.h:247`).
- `TUD_HID_DESC_LEN = 9 + 9 + 7 = 25` (`src/device/usbd.h:338`).
- `TUD_HID_INOUT_DESC_LEN = 9 + 9 + 7 + 7 = 32` (`src/device/usbd.h:351`).
- `TUD_HID_DESCRIPTOR` emits: 9-byte interface + 9-byte HID descriptor + 7-byte IN endpoint. `TUD_HID_INOUT_DESCRIPTOR` emits: 9-byte interface + 9-byte HID descriptor + 7-byte OUT endpoint + 7-byte IN endpoint; the HID descriptor has `bcdHID=0x0111`, `bNumDescriptors=1`, `bDescriptorType=0x22`, `wDescriptorLength=_report_desc_len` (`src/device/usbd.h:342-363`).
- For `_boot_protocol=0` (`HID_ITF_PROTOCOL_NONE`), the interface descriptor has `bInterfaceClass=3` (`TUSB_CLASS_HID`), `bInterfaceSubClass=0`, `bInterfaceProtocol=0`; for boot keyboard (`_boot_protocol=1`), subclass 1 and protocol 1.
- `TUD_HID_REPORT_DESC_FIDO_U2F(report_size)` exists in TinyUSB 0.21.0 (`src/class/hid/hid_device.h:440-460`) and uses `HID_USAGE_PAGE_FIDO=0xF1D0`, `HID_USAGE_FIDO_U2FHID=0x01`, `HID_USAGE_FIDO_DATA_IN=0x20`, `HID_USAGE_FIDO_DATA_OUT=0x21` (`src/class/hid/hid.h:818`, `src/class/hid/hid.h:1794-1798`). For `report_size=64` it expands to exactly **34 bytes**:
  `06 D0 F1 09 01 A1 01 09 20 15 00 26 FF 00 75 08 95 40 81 02 09 21 15 00 26 FF 00 75 08 95 40 91 02 C0`.
  - Report descriptor sizes compiled from the project macros with `NKRO_ENABLE` and `MOUSEKEY_ENABLE` (both set in `CMakeLists.txt:14-16`):
  - `desc_boot_report` = **65 bytes** (`TUD_HID_REPORT_DESC_KEYBOARD()`; TinyUSB 0.21.0 uses 2-byte usage/logical maxima).
  - Keyboard report with report ID 1 = **67 bytes** (65 + 2-byte `HID_REPORT_ID`).
  - Project NKRO report with report ID 5 = **59 bytes** (`KEYBOARD_REPORT_BITS=15` from `components/tmk_core/common/report.h:114`).
  - Project mouse report with report ID 2 = **63 bytes**.
  - `desc_hid_report` composite = **189 bytes** (67 + 59 + 63).
  - `desc_fido_report` = **34 bytes**.

Current configuration total: `9 + 25 + 25 = 59` bytes (`hid_desc.c:39-40`). Proposed configuration total: `9 + 25 + 25 + 32 = 91` bytes. `ITF_NUM_TOTAL` changes from 2 to 3.

### 3.2 Proposed interface and descriptor table

Add `ITF_NUM_FIDO` before `ITF_NUM_TOTAL` in `components/hid_desc/include/hid_desc.h:37-40`:

| Interface | Name | Class / SubClass / Protocol | Endpoints | wMaxPacketSize | bInterval | Report descriptor | Descriptor bytes |
|---|---|---|---|---|---|---|---|
| 0 | Boot keyboard | HID (3) / Boot (1) / Keyboard (1) | `0x83` IN | 16 | 10 | `desc_boot_report`, 65 B | 25 |
| 1 | Composite HID | HID (3) / None (0) / None (0) | `0x84` IN | 16 | 10 | `desc_hid_report`, 189 B (IDs 1, 5, 2) | 25 |
| 2 | FIDO/U2F | HID (3) / None (0) / None (0) | `0x01` OUT, `0x81` IN | 64 each | 1 | `desc_fido_report`, 34 B (no report ID) | 32 |

Configuration descriptor (9 bytes): `TUD_CONFIG_DESCRIPTOR(1, ITF_NUM_TOTAL, 0, TUSB_DESC_TOTAL_LEN, TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP, 500)`, with `bNumInterfaces=3`, `wTotalLength=91`, remote-wakeup attribute retained, `bMaxPower=500 mA` unchanged. No interface association descriptor (IAD) is needed because each HID interface is an independent single-interface function; IADs are for multi-interface functions such as CDC.

Proposed FIDO descriptor call:

```c
#define FIDO_EPSIZE 64
#define EPNUM_FIDO_OUT 0x01
#define EPNUM_FIDO_IN  0x81

// Prefer a literal 34-byte descriptor for version independence; TinyUSB 0.21.0
// TUD_HID_REPORT_DESC_FIDO_U2F(64) emits exactly these bytes.
static const uint8_t desc_fido_report[] = {
    0x06, 0xD0, 0xF1, 0x09, 0x01, 0xA1, 0x01, 0x09, 0x20,
    0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95, 0x40,
    0x81, 0x02, 0x09, 0x21, 0x15, 0x00, 0x26, 0xFF, 0x00,
    0x75, 0x08, 0x95, 0x40, 0x91, 0x02, 0xC0
};

TUD_HID_INOUT_DESCRIPTOR(
    ITF_NUM_FIDO, STRID_HID, 0, sizeof(desc_fido_report),
    EPNUM_FIDO_OUT, EPNUM_FIDO_IN, FIDO_EPSIZE, 1)
```

 The FIDO HID interface has **no report ID**: every 64-byte report is one CTAPHID packet. Header byte order follows CTAPHID: bytes 0–3 are the 4-byte `CID` in network/big-endian order (the channel identifier allocated by `INIT`, treated as a 32-bit big-endian value; bytes are copied unchanged from `INIT`), byte 4 is `CMD`, byte 5 is `BCNTH` and byte 6 is `BCNTL` (16-bit big-endian `BCNT`, max 7609), and bytes 7–63 are up to 57 bytes of `DATA` (zero-padded for short messages). Continuation packets are 64 bytes: bytes 0–3 are the same `CID`, byte 4 is `SEQ` (`0x00` for the first/only continuation packet, `0x01..0x7F` for subsequent packets; the `0x80` bit is reserved and must be 0), and bytes 5–63 are up to 59 bytes of data (zero-padded). Up to 128 continuation packets (SEQ `0x00..0x7F`) carry the 7609-byte maximum (57 + 128×59). CTAPHID errors use a normal initiation packet response with `CMD=0xBF` and a 1-byte payload; the `SEQ` high bit is not used for errors or control. Existing boot/composite interfaces keep their current report IDs and 16-byte packet sizes unchanged.

Keep the boot keyboard as interface 0 and do not reorder existing interfaces: BIOS/UEFI boot-protocol firmware expects the boot keyboard on the first HID interface, and interface-number stability avoids host-side binding regressions.

### 3.3 Endpoint allocation and ESP32-S3 constraints

TinyUSB 0.21.0’s ESP32-S3 DWC2 port declares `ep_count=7`, `ep_in_count=5`, and `otg_dfifo_depth=256` (`src/portable/synopsys/dwc2/dwc2_esp32.h:51`). `dfifo_alloc` enforces `epnum < ep_count` (7) and, for IN endpoints, a count check `allocated_epin_count < ep_in_count` (5) (`src/portable/synopsys/dwc2/dcd_dwc2.c:204-228`). It does not enforce an IN endpoint-number range; the limit is the number of concurrently allocated IN endpoints.

Current descriptors allocate EP0 IN (control), EP3 IN (`0x83`), and EP4 IN (`0x84`): 3 IN allocations. Adding one FIDO IN endpoint consumes the 4th of the 5 IN slots. **Choose EP1 OUT (`0x01`) and EP1 IN (`0x81`)**: both are free, EP1 OUT is within the 7 endpoint slots, and EP1 IN is a low-numbered free endpoint pair with headroom in the 7-endpoint / 5-IN controller budget; EP2 remains free for future use. EP5 IN (`0x85`) would also consume the 4th IN slot and pass `epnum < ep_count` (7); this design makes no count-based hardware prohibition of EP5 IN claim. EP1 is chosen as the conservative low-numbered pair with clear headroom.

The existing keyboard endpoints remain 16 bytes with interval 10. The FIDO endpoints must be **64 bytes** because CTAPHID packets are 64 bytes; the current `ESP32S3_EPSIZE=16` is insufficient. `CFG_TUD_HID_EP_BUFSIZE` defaults to 64 in TinyUSB 0.21.0 (`src/class/hid/hid_device.h:46-47`), so the 64-byte HID report fits without changing that default; implementation should assert `CFG_TUD_HID_EP_BUFSIZE >= 64` and that the HID OUT/IN descriptor sizes are 64.

`bInterval=1` ms is chosen for responsive CTAPHID transactions; the endpoint is only active when USB is enumerated, and keyboard endpoints remain at 10 ms. If power/throughput validation on bus-powered hubs shows an issue, raising the interval (for example to 5 ms) is a descriptor-only change with no protocol change.

### 3.4 TinyUSB configuration and callback changes

- **HID instance count:** `CONFIG_TINYUSB_HID_COUNT` must become 3 (`sdkconfig:2655` currently 2). The inspected esp_tinyusb 1.7.6 Kconfig allows 0–4 HID interfaces. `tests/check_static.py:3403` currently pins `CONFIG_TINYUSB_HID_COUNT=2`; the implementation PR must update `sdkconfig` and that invariant intentionally (this ADR changes no files).
- **Report descriptor callback:** `tud_hid_descriptor_report_cb` (`hid_desc.c:217-223`) must return `desc_boot_report` for `ITF_NUM_BOOT_KB`, `desc_hid_report` for `ITF_NUM_COMPOSITE`, and `desc_fido_report` for `ITF_NUM_FIDO`. TinyUSB passes the HID instance index; interface numbers 0/1/2 and instance indices 0/1/2 align in this configuration.
- **OUT report callback:** TinyUSB delivers interrupt OUT endpoint data through `tud_hid_set_report_cb(instance, 0, HID_REPORT_TYPE_OUTPUT, buffer, len)` (`src/class/hid/hid_device.c:386-416`). The current callback (`hid_desc.c:238-265`) treats `report_id == 0` as keyboard LEDs. It must first check the instance/interface: route `ITF_NUM_FIDO` OUT packets to the CTAPHID receive path and never interpret them as LEDs; keep keyboard LED handling for interfaces 0/1 only.
- **Protocol callback:** TinyUSB invokes `tud_hid_set_protocol_cb(instance, protocol)` for HID SET_PROTOCOL (`src/class/hid/hid_device.c:367-373`). The current handler updates global `keyboard_protocol` unconditionally (`hid_desc.c:267-271`). Guard it so only keyboard interfaces (0/1) alter `keyboard_protocol`; the FIDO interface must not change keyboard boot/report mode.
- **IN path:** CTAPHID sends 64-byte IN reports with `tud_hid_n_ready(ITF_NUM_FIDO)` and `tud_hid_n_report(ITF_NUM_FIDO, 0, packet, 64)`; report ID 0 means no report-ID prefix (`src/class/hid/hid_device.c:113-132`). Use `tud_hid_report_complete_cb` to release the pending IN packet and send the next queued packet. The existing keyboard path uses `tud_hid_n_ready(0)` and `tud_hid_n_report(intf_num, ...)`; keep those calls unchanged.
- **Control requests:** `tud_hid_get_report_cb` currently returns 0 (`hid_desc.c:225-234`). FIDO normally uses interrupt endpoints; unsupported GET_REPORT/SET_REPORT control requests should stall or return no data without affecting keyboard LEDs.
- **Memory:** no PSRAM (`sdkconfig:1535`). CTAPHID maximum message size is 7609 bytes; Phase 1 U2F messages are small, but Phase 2 CBOR reassembly must use bounded static buffers or explicit heap checks. Avoid unbounded allocation in the TinyUSB task (stack 4096, priority 5 in `sdkconfig:2600-2601`).
- **Descriptor version risk:** `TUD_HID_INOUT_DESCRIPTOR` is available in TinyUSB 0.21.0; the project manifest requests `esp_tinyusb ^1.4.4`. Verify the resolved component version and prefer the literal 34-byte FIDO report descriptor so the design does not depend on a specific TinyUSB FIDO macro being present. If a custom descriptor is needed, keep the same byte layout above.

### 3.5 Per-OS enumeration and binding

- **Linux:** The HID class driver binds each HID interface; FIDO appears as a separate `hidraw` node with usage page `0xF1D0`. `libfido2`/OpenSSH access it through `hidraw` (no kernel driver). Udev rules should grant access to the logged-in user (for example `TAG+="uaccess"` or a dedicated group) and avoid world-writable nodes. Validate with `lsusb -v -d <VID>:<PID>`, `lsusb -t`, reading `/sys/class/hidraw/hidrawN/device/report_descriptor`, and `fido2-token -L`.
- **macOS:** IOHID/IOKit binds the HID interfaces; no kernel extension is needed. `libfido2` uses the IOHID backend. Validate with `system_profiler SPUSBDataType`, `ioreg -p IOUSB -l`, and `fido2-token -L`.
- **Windows:** The HID class driver (`HidUsbf`/HIDAPI) binds the FIDO interface; do not require WinUSB/libusb. Windows may expose each HID interface as a separate HID device in Device Manager. `libfido2` uses the Windows HIDAPI backend. Validate with Device Manager, HID descriptor tools, and the selected OpenSSH build; Windows OpenSSH SK support is version/build-dependent and is an explicit validation task (Section 6, Section 8).
- **OpenSSH SK provider:** OpenSSH `ssh-keygen`/`ssh`/`ssh-add` call the `ssh-sk-helper` provider (`libfido2` on typical Unix builds). `SSH_SK_PROVIDER` can select an alternate provider library on some builds; record the provider path and `ssh -V` in test evidence. The provider discovers the FIDO HID interface by usage page `0xF1D0`/usage `0x01` and uses CTAPHID.
- **Host access security:** Any host process with access to the `hidraw` node can send CTAPHID commands, but cannot extract private keys; it can only request signatures and must still obtain physical user confirmation. Restrict `hidraw` permissions to the desktop user/session and document the udev rule.

### 3.6 Coexistence with keyboard/NKRO/mouse and suspend/resume

The FIDO interface is independent: its endpoints (`0x01`/`0x81`, 64 B) do not share the keyboard endpoints (`0x83`/`0x84`, 16 B), and its report descriptor has no report IDs. Keyboard/mouse reporting continues to use interfaces 0/1 unchanged. The FIDO prompt UI must suppress host keyboard output while modal (Section 5.5), but this is a firmware input-capture rule, not a USB endpoint conflict.

On USB suspend, cancel pending CTAPHID transactions and pending FIDO prompts (return timeout/cancel), zeroize temporary buffers, and leave the keyboard state clean. On resume, reset the CTAPHID channel table and require a fresh `INIT`. Remote wakeup remains enabled at the configuration level; FIDO does not add a new wakeup source.

Enumeration regression expectations: existing descriptors for interfaces 0/1 must remain byte-identical except for the configuration descriptor’s `bNumInterfaces` and `wTotalLength`; existing endpoint addresses, packet sizes, intervals, report IDs, and boot protocol behavior must be unchanged. Test tools should parse and compare the full configuration descriptor before/after.

---

## 4. Security Boundary and Threat Model

### 4.1 Key ownership and non-export

- All FIDO credential private keys are generated on the ESP32-S3 using `esp_fill_random` (the existing password manager already uses this CSPRNG; `README.md:137`).
- Private keys (credential and attestation), wrapped key-handle/attestation plaintext, master key, and PIN material must never be displayed, logged, typed to the host, or exported over BLE/USB/Web. Status screens show only non-secret counts/state.
- The host receives only public keys, opaque key handles, signatures, counters, and standard U2F/CTAP status data.
- **Attestation (Phase 1):** the U2F `REGISTER` response returns the DER encoding of a per-device self-signed X.509 v3 attestation certificate generated on-device at first `fido` credential initialization; the attestation private key is wrapped with the device master key in `fido/att_key` and the certificate DER is stored in `fido/att_cert` (Sections 4.5 and 4.6). No certificate chain, vendor trust anchor, batch attestation, or FIDO certification claim is made; the self-signed certificate attests only to this device’s generated attestation key. OpenSSH typically does not require a trusted attestation chain, but DER parsing, self-signature, and validity behavior must be validated in Phase 1 tests.

### 4.2 U2F non-resident key handle design

Phase 1 uses non-resident credentials: the device does not store one record per SSH key. Instead, it returns an opaque, authenticated, encrypted key handle to the host and recovers the private key when the host presents the handle during authentication.

**Key handle layout (64 bytes):**

| Offset | Size | Field | Notes |
|---|---|---|---|
| 0 | 2 | Magic `"FK"` (`0x46 0x4B`) | Reject wrong magic |
| 2 | 1 | Handle version = 1 | Reject unknown versions |
| 3 | 1 | Flags | Bit 0: user-presence required; bit 1: reserved/Phase 2 marker; others must be 0 |
| 4 | 12 | Nonce | Fresh random nonce per credential |
| 16 | 32 | Ciphertext | AES-256-GCM encryption of the P-256 private scalar `d` (32-byte big-endian) |
| 48 | 16 | Tag | AES-256-GCM authentication tag |

**Wrapping key derivation and AEAD:**

- Device master key `K_master` is 32 bytes.
- Per-handle wrapping key: `K_wrap = HMAC-SHA256(K_master, "fido-kh-v1" || nonce)` (32 bytes). Using HMAC-SHA256 avoids depending on `CONFIG_MBEDTLS_HKDF_C` (currently not set at `sdkconfig:2263`); mbedTLS SHA-256/HMAC is already used by the password manager (`password_crypto_mbedtls.c`).
- Encrypt `d` with AES-256-GCM using `K_wrap`, the 12-byte nonce, and AAD = `"FK" || version || flags || appIdHash`, where `appIdHash = SHA-256(application)` (for OpenSSH default U2F, application is `"ssh:"`).
- On authentication, require handle length 64, valid magic/version/flags, recompute `K_wrap`, and decrypt with the AAD built from the current request’s `appIdHash`. Authentication failure, wrong appId, unknown version, or malformed handle must fail closed and zeroize temporary buffers.
- The handle binds the credential to the application/RP identity: a handle copied to a different appId (or another device with a different master key) fails GCM authentication.
- Key handle format versioning is explicit; changing AAD/layout requires a new version and migration/compatibility decision.

**Alternative considered:** server-side handle reference (device stores one NVS record per credential and returns an ID). Rejected for Phase 1 because non-resident U2F keys can be created on many hosts without consuming NVS, and because it adds record-count/capacity limits and NVS wear. Resident credentials remain a Phase 2 feature.

### 4.3 Signature counter

- Use a **global, monotonic 32-bit signature counter** in NVS namespace `fido`, key `ctr`. U2F/CTAP1 does not return an updated key handle during authentication, so storing a live counter inside the opaque key handle cannot work; NVS is authoritative.
- **Persisted invariant:** `ctr` stores the **persisted exclusive upper bound / next window base `P`**, not the base of the current window. The current window is `[B, P)` with `P = B + 256`. Before the device issues (signs with) any counter value `v` in `[B, P)`, `P` must already have been persisted atomically to NVS. Every issued value satisfies `B <= v < P`. When the window is exhausted (`v + 1 == P`), the device reserves the next window `[P, P + 256)` by atomically persisting `P' = P + 256` before using it; it then issues values starting at `P` (`P <= v < P'`). A new bound is reserved only if `P' <= 0xFFFFFFFF`; bounds remain 256-aligned, so no partial clamped window is ever created.
- **Boot and power-loss recovery:** on every boot, load the persisted `P` and resume **exactly at `P`**, skipping any unused remainder of the previous window; never resume below the persisted `P`. Power loss can therefore skip forward (values in the unused remainder are never issued) but can never reissue a value below the last persisted bound. Example: after first initialization persists `P = 256` (window `[0, 256)`), issuing 10 values and losing power causes the next boot to resume at `256`; before issuing values in `[256, 512)` it persists `P = 512`. Repeated reboots resume at the last persisted `P` and persist the next bound before any new window value is issued, so no value below `P` is ever reissued.
- **Failure behavior:** if NVS write/commit of `P` fails, do not sign; return a storage error and show an error on the LCD. Fail closed before reserving a bound that would exceed `0xFFFFFFFF`; never wrap. With 256-aligned bounds, the largest persistable bound is `0xFFFFFF00`, so the last usable window is `[0xFFFFFE00, 0xFFFFFF00)` and the largest emittable value is `0xFFFFFEFF`: `P = 0xFFFFFF00` is persisted before issuing any value in `[0xFFFFFE00, 0xFFFFFF00)`; once values through `0xFFFFFEFF` are exhausted, the next reservation would require `P' = 0xFFFFFF00 + 256 = 0x100000000 > 0xFFFFFFFF`, so the device fails closed (persisted `P` remains `0xFFFFFF00`) and requires credential reset. On factory reset/credential reset, the counter, master key material, and attestation identity are erased and reinitialized; old key handles become invalid because the master key is erased/rotated, and servers may observe counter regression and should re-enroll.
- **Residual rollback risk:** a full-flash rollback to an older image/NVS snapshot could restore an older counter bound. Flash Encryption + Secure Boot protect flash contents, but ESP32-S3 has no hardware monotonic counter; this is a residual risk documented in Section 4.7 and a reason to consider a secure element for production.
- Phase 2 resident keys may use per-credential counters in NVS in addition to the global counter; the exact policy is a Phase 2 decision.

### 4.4 User presence, rate limiting, and PIN

- **Phase 1:** Every `REGISTER` and `AUTHENTICATE` requires physical user presence: the device displays a confirmation prompt on the LCD and accepts only local Enter/button confirmation; Esc cancels; 30 s timeout. The host cannot confirm. Registration and authentication are never silently approved.
- **Rate limiting:** Phase 1 has no PIN. Confirmation prompts and per-channel single-outstanding-request rules limit abuse; repeated host requests require repeated physical actions. CTAPHID `CHANNEL_BUSY` handles concurrent requests.
- **Phase 2:** Optional `clientPIN`/UV. PIN entry must be on the device keyboard matrix with LCD masked entry, never via host keyboard (host keyloggers). CTAP2 PIN/UV auth protocol, retry counter, and lockout policy are Phase 2 scope; PIN/UV is disabled/hidden in Phase 1.

### 4.5 NVS storage layout and size budget

Phase 1 adds a new namespace `fido` separate from `pwvault`:

| NVS key | Content | Approximate user bytes | Notes |
|---|---|---|---|
| `meta` | Magic, format version, flags (enabled/disabled, phase, initialized), master-key material or salt, handle-format version, attestation format version | 64–128 B | Encrypted by NVS encryption in hardened builds; never logged; committed last during first initialization |
| `ctr` | Magic/version + 32-bit persisted exclusive upper bound / next window base `P` | 8–16 B | Updated only when reserving a window; `P` is always persisted before emitting any value `< P` |
| `att_key` | Wrapped per-device P-256 attestation private key: raw 32-byte big-endian scalar encrypted with AES-256-GCM, stored as magic `"FA"`, version, flags, 12-byte nonce, 32-byte ciphertext, 16-byte GCM tag (64 B total) | 64 B | AES-256-GCM under `K_att = HMAC-SHA256(K_master, "fido-att-v1" || nonce)`, AAD `"FA" || version || flags`; same wrapping discipline as key handles; encrypted by NVS encryption in hardened builds |
| `att_cert` | Self-signed X.509 v3 attestation certificate DER | ≤ 640 B (expected roughly 400–500 B; confirm exact size in host tests) | Hard cap `FIDO_ATT_CERT_MAX = 640`; DER only; generated once at first initialization |
| `rk_*` (Phase 2 only) | Resident credential records | ~100–300 B each | Not in Phase 1; capacity/partition decision required |

NVS stores items in 32-byte entries (`NVS_CONST_ENTRY_SIZE = 32`, 126 entries per 4 KiB page in ESP-IDF 5.4.x, verified against ESP-IDF 5.4.3 in the project's fork tree, `components/nvs_flash/private_include/nvs_constants.h:23-27`); each variable-length blob uses one 32-byte index entry plus one 32-byte entry per 32 bytes (rounded up) of blob data. Worst-case Phase 1 `fido` user data is 128 + 16 + 64 + 640 = 848 bytes, occupying 5 + 2 + 3 + 21 = 31 entries (992 bytes), plus one namespace record (32 bytes) and shared page overhead: about 1.0 KiB of NVS entry capacity (32 of 126 entries in one 4 KiB page). Existing NVS is only 16 KiB (`partitions.csv:3`) and is shared with password vault records (41–111 bytes each; `README.md:136`), keymap layouts (`components/keymap/layout_store.c`), BLE bonds, and WiFi configuration. Phase 1 is expected to fit, but the implementation must measure free NVS space and handle `ESP_ERR_NVS_NOT_ENOUGH_SPACE` as a visible storage error. Phase 2 resident keys will likely require enlarging the `nvs` partition or adding a dedicated FIDO data partition; because the partition table is currently pinned by `tests/check_static.py:3410-3460` and README documents a full-reflash migration (`README.md:226`), that is an explicit Phase 2 gate.

**First initialization, atomicity, and corruption policy:** all of `meta`, `ctr`, `att_key`, and `att_cert` are created under a single `fido` first-init lock. Write `att_key`, `att_cert`, and the initial `ctr` (`P = 256`) first, then commit `meta` with the initialized flag, magic, and versions last; if power is lost before the `meta` commit, the next initialization sees uninitialized/absent `meta`, overwrites orphaned blobs, and retries. Once `meta` is initialized, if `att_key` or `att_cert` is missing, corrupt, fails GCM authentication, or fails DER/self-signature validation, the device fails closed (`Storage error`/attestation error) and requires explicit credential reset; it does not silently regenerate a new attestation identity under the existing master key. Reset erases the whole `fido` namespace and the next initialization generates a new master key, attestation key, and certificate.

### 4.6 Secure Boot, Flash Encryption, NVS encryption, eFuse, and provisioning

 A credible hardened build must enable and provision the following (using eFuse/OTP one-time-programmable key blocks where applicable):

1. **Secure Boot v2:** sign bootloader and application images; burn the public digest/key into eFuse. `CONFIG_SECURE_BOOT` is currently not set (`sdkconfig:464`); v2 RSA support is available (`sdkconfig:461-462`). OTA images must be signed; the web OTA handler (`components/web/keymap_server.c:241-315`) relies on bootloader verification rather than app-level verification.
2. **Flash Encryption:** enable XTS-AES flash encryption in release mode; burn the flash-encryption key in eFuse; protects app, NVS, and key material at rest. Currently disabled (`sdkconfig:465`, `sdkconfig:3127`).
3. **NVS encryption:** enable `CONFIG_NVS_ENCRYPTION` (currently off, `sdkconfig:2305`). Two IDF-supported schemes:
   - **HMAC-based scheme (preferred for this layout):** derive NVS keys from an eFuse HMAC key (`HMAC_UP` purpose, 32-byte key, never readable) and scheme configuration; avoids adding a `nvs_keys` partition to the current 16 KiB NVS layout. Requires eFuse provisioning and IDF config options (`CONFIG_NVS_SEC_KEY_PROTECTION_SCHEME` HMAC variant; verify exact Kconfig names against the resolved IDF version).
   - **Flash-encryption key-partition scheme:** requires a 4 KiB `data/nvs_keys` partition marked encrypted; `partitions.csv` has no such partition and no free 4 KiB gap before `ota_0` at `0x10000`. Adding it requires moving/resizing partitions and a full reflash.
4. **Master key provisioning:** In a hardened build, derive `K_master` via the HMAC peripheral from the eFuse HMAC key and a per-device random salt stored in `fido/meta`; the eFuse key is not readable. In a prototype build without NVS encryption, a random `K_master` stored in NVS is acceptable only for development, because an NVS/flash dump exposes the master key and all wrapped credentials/attestation key.
5. **eFuse read protection and debug lockdown:** after provisioning, enable read protection for key blocks; disable JTAG and USB Serial/JTAG (`CONFIG_USJ_ENABLE_USB_SERIAL_JTAG=y` is currently enabled, `sdkconfig:1290`); disable ROM download mode and direct boot as appropriate for production; disable or restrict UART console logging (`sdkconfig:1619-1629`); keep the development provisioning path separate and documented. Locking these irreversibly affects recovery; see Section 4.9.
6. **mbedTLS/hardware crypto:** P-256, ECDSA, AES-GCM, SHA-256 are available (`sdkconfig:2172-2184`, `2225`, `2245`, `2249`). Hardware MPI is disabled (`sdkconfig:2176`) and ATCA hooks are off (`sdkconfig:2179-2180`); measure P-256 sign latency and stack usage. Deterministic ECDSA is enabled (`sdkconfig:2184`), which reduces RNG dependence for signing but does not replace secure key storage.
7. **X.509 attestation key/cert generation (Phase 1):** generate the P-256 attestation key on-device using `esp_fill_random`/mbedTLS ECP, export the raw 32-byte big-endian private scalar for wrapping into `att_key` (e.g. `mbedtls_ecp_export()` followed by `mbedtls_mpi_write_binary()`, or `mbedtls_ecp_write_key_ext()`; APIs verified in mbedTLS 3.6.5 in the ESP-IDF 5.4.3 fork tree), build a self-signed X.509 v3 certificate with mbedTLS (`mbedtls_x509write_crt_*`, DER output via `mbedtls_x509write_crt_der()`, using the library's PK/ASN.1 writers for the certificate and SubjectPublicKeyInfo), and enforce `FIDO_ATT_CERT_MAX = 640` bytes (expected roughly 400–500 B). Certificate fields: version 3; random positive 64-bit serial from `esp_fill_random` (MSB cleared); subject and issuer identical `O=ESP32 Keyboard, CN=ESP32-S3 FIDO U2F Attestation` (fixed, no user data); fixed UTC validity `2026-01-01T00:00:00Z` to `2046-01-01T00:00:00Z` (20 years, avoiding any device clock dependency); BasicConstraints `CA:FALSE`; KeyUsage `digitalSignature`; ECDSA P-256 with SHA-256 signature. In the inspected ESP-IDF 5.4.x tree (verified against ESP-IDF 5.4.3 in the project's fork tree), mbedTLS Kconfig exposes only PEM parse/write and X.509 CRL/CSR parse (`CONFIG_MBEDTLS_PEM_WRITE_C=y` at `sdkconfig:2235`; CRL/CSR parse at `sdkconfig:2236-2237`); there are no `CONFIG_MBEDTLS_X509_CREATE_C`, `CONFIG_MBEDTLS_X509_CRT_WRITE_C`, `CONFIG_MBEDTLS_ASN1_WRITE_C`, or `CONFIG_MBEDTLS_PK_WRITE_C` Kconfig symbols. The ESP-IDF port header `components/mbedtls/port/include/mbedtls/esp_config.h` unconditionally defines `MBEDTLS_ASN1_WRITE_C` (line 1754), `MBEDTLS_PK_WRITE_C` (line 2400), `MBEDTLS_X509_CREATE_C` (line 2826), and `MBEDTLS_X509_CRT_WRITE_C` (line 2839), along with `MBEDTLS_BASE64_C`, `MBEDTLS_OID_C`, `MBEDTLS_BIGNUM_C`, `MBEDTLS_MD_C`, and `MBEDTLS_PK_C`; therefore no sdkconfig change is required on this IDF version, but the implementation must compile-time assert `MBEDTLS_X509_CRT_WRITE_C`, `MBEDTLS_X509_CREATE_C`, `MBEDTLS_ASN1_WRITE_C`, and `MBEDTLS_PK_WRITE_C` (and enable the corresponding `CONFIG_MBEDTLS_*` options if using an IDF/mbedTLS configuration where they are Kconfig-gated). `CONFIG_MBEDTLS_HAVE_TIME_DATE` is disabled (`sdkconfig:2183`), so the device does not validate host time; fixed dates are used and validated by the host. PEM output is not needed because `REGISTER` returns DER, though `CONFIG_MBEDTLS_PEM_WRITE_C` is already enabled.

**Provisioning ceremony (production):**

1. Build signed bootloader/app with Secure Boot v2 + Flash Encryption release mode; record firmware digest/version.
2. On a controlled provisioning station, flash the signed image, generate/burn eFuse keys (Secure Boot digest, flash-encryption key, HMAC key for NVS/master key) with read protection, and enable JTAG/download-mode lockdown.
3. First boot verifies secure boot, initializes encrypted NVS, generates device-specific salt/master key material, writes `fido/att_key`, `fido/att_cert`, and the initial counter bound (`ctr` with `P = 256`), commits `fido/meta` last, and runs a self-test (key-handle wrap/unwrap, P-256 sign/verify, attestation certificate DER parse/self-signature verify, counter bound persist) before enabling the FIDO interface.
4. Verify `fido` operations and record device serial/public identity; never expose master key, HMAC key, or private key material in logs or test reports.
5. After provisioning, firmware updates are signed OTA images only; physical recovery requires the documented factory/production path.

**OTA interaction:** signed OTA updates must preserve the `fido` namespace and NVS encryption keys so existing key handles remain valid. Enabling `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE` (currently off, `sdkconfig:450`) is recommended for production, but rollback protection and flash/NVS snapshot rollback must be considered together. Firmware must keep key-handle version compatibility or explicitly reject old handles with a clear error.

### 4.7 Threat model

| Threat | Mitigation in this design | Residual risk / notes |
|---|---|---|
| Host malware | Private keys never leave device; every signature requires local physical confirmation; host cannot read NVS; key handles are authenticated ciphertext | Malware can request signatures and social-engineer the user to press Enter; prompt shows only RP hash/action, not host context. Host can DoS USB/FIDO. |
| Evil maid / physical thief | Secure Boot + Flash Encryption + NVS encryption; eFuse read protection; JTAG/download-mode lockdown; device-bound master key; credential reset invalidates handles | Without secure element, sophisticated physical/fault attacks on ESP32-S3 are possible; device theft still allows use if user confirms; no tamper-resistant enclosure. |
| Supply chain | Signed firmware, reproducible build/provisioning record, eFuse key ceremony, controlled provisioning station | ESP32-S3 module/component provenance and provisioning station trust must be managed; no certified secure element root of trust. |
| Debug port / download mode | Disable JTAG/USB-JTAG and ROM download mode after provisioning; restrict UART console; read-protect eFuse keys | Development units remain open; recovery/bricking tradeoff; test fixtures must not leak keys. |
| USB bus sniffing | Public keys, handles, challenges, and signatures are public; private key never on bus; counter is public | Signatures/challenges are observable (normal FIDO); no confidentiality requirement for U2F messages. |
| Fault injection / glitching | Keep crypto operations bounded, verify GCM tag before use, fail closed on counter/storage errors, validate all lengths; consider secure element for high-assurance | ESP32-S3 single-chip lacks dedicated tamper/fault countermeasures; fault attacks on key unwrap/signing remain a residual risk. |
| NVS readout / flash dump | NVS encryption + Flash Encryption + master key in eFuse/HMAC; no plaintext private keys stored; prototype build is explicitly not hardened | If encryption is not provisioned, NVS dump exposes master key and wrapped credentials; NVS names/metadata may still leak state. |
| Replay | Fresh host challenge verified in signature; signature covers appIdHash/challenge/UP/counter; key handle AEAD binds appId/version/flags | Counter rollback via full flash snapshot is possible without hardware monotonic counter; server-side counter checks help. |
| Lost device | Credentials device-bound; no export/backup; reset invalidates handles; server should revoke old public keys | Attacker with device can still authenticate if user confirms; no remote wipe. |
| Factory reset | Physical confirmation on LCD; erase `fido` namespace/master key/counter/attestation identity; old handles fail AEAD; full NVS erase also wipes vault/keymaps | Reset is destructive; counter resets to zero and next init creates a new attestation identity; user must re-enroll keys; reset cannot be undone. |
| Malicious USB descriptor / host control requests | Fixed descriptors, strict CTAPHID length/sequence validation, stall unsupported requests, no keyboard protocol change from FIDO interface | Host can still send malformed traffic; fuzz/negative tests required. |
| Password-manager key typing path abuse | FIDO keys are never typed/exported; separate namespace and APIs from `pwvault` | Shared NVS/flash compromise affects both if hardening absent. |

### 4.8 ESP32-S3 single-chip vs external secure element

| Option | Key generation/signing/storage | Counter rollback/tamper | Attestation | Side-channel / physical | Interface, cost, power, BOM | Driver/firmware effort | Supply/availability | Assessment |
|---|---|---|---|---|---|---|---|---|
| **ESP32-S3 only** | Software/mbedTLS P-256; keys wrapped in NVS/flash-encrypted storage; master key from NVS or eFuse HMAC | Global counter in NVS; full-flash snapshot rollback possible; no hardware monotonic counter | Device-generated/self-signed only; no FIDO attestation chain | No dedicated tamper/fault countermeasures; debug lockdown helps | Internal; lowest BOM; existing hardware; no extra power rail | Lowest; uses existing mbedTLS/NVS | Existing ESP32-S3 supply | Prototype/personal-use only after hardening; not equivalent to certified UKey/vault; not FIDO-certified |
| **Microchip ATECC608B** | Hardware ECC P-256 key generation/signing/storage; limited key slots; AES/HMAC; no native U2F/CTAP2 and no Ed25519 | Hardware key isolation; limited monotonic counters; no general rollback-proof credential counter | Attestation certificate chain possible via provisioning | Hardware countermeasures; better than MCU-only | I2C; low BOM cost; low power; small footprint | Medium: ESP-IDF ATCA/mbedTLS integration exists (`CONFIG_MBEDTLS_ATCA_HW_ECDSA_SIGN/VERIFY` currently off, `sdkconfig:2179-2180`); FIDO protocol still on ESP32 | Generally available; validate lifecycle/pricing | Good P-256 secure key storage/signing co-processor for Phase 1/CTAP2 ES256; not a drop-in FIDO key; Ed25519-sk needs another SE or software key |
| **NXP SE050** | Secure element with ECC/RSA/AES and secure storage; applet-based; no native FIDO protocol | Hardware secure storage/counters; tamper resistance; rollback policy depends on applet/design | Attestation supported by SE; provisioning required | Strong secure element | I2C; medium BOM cost; low power; extra component | High: Plug&Trust middleware/applet integration, provisioning, FIDO protocol on MCU | Availability/procurement must be validated | Production secure-element candidate for P-256 after validation; EdDSA/FIDO applet support must be confirmed with vendor |
| **ST ST33 / STSAFE** | ST33 secure element family used in FIDO-certified keys; secure key storage, ECC, secure firmware/applets; STSAFE-A110 is a secure element | Hardware tamper resistance and secure counters (device-dependent) | Attestation/provisioning possible with vendor tooling | High (CC/EAL-class hardware, device-dependent) | I2C/SPI; higher BOM cost; low power; extra component | High: secure applet/firmware, provisioning, certification process, NDA/vendor support | Vendor-dependent; validate part number/availability | Production UKey/certified path if FIDO certification/attestation/tamper resistance is required; not a drop-in module |
| **Infineon OPTIGA Trust M** | Secure element with ECC/RSA/AES, secure storage, attestation; no native FIDO protocol | Hardware secure storage; rollback/tamper protections device-dependent | Attestation supported via provisioning | Strong secure element | I2C; medium BOM cost; low power; extra component | High: OPTIGA library, provisioning, FIDO protocol on MCU | Generally available; validate part/revision | Production secure-storage candidate for P-256 after validation; EdDSA and FIDO certification not implied |

*Note:* Exact secure-element features (EdDSA support, monotonic counters, FIDO applets, attestation chains, pricing, and lifecycle) must be validated against current vendor datasheets and samples; this table is an architecture comparison, not a procurement commitment.

**Conclusion:** ESP32-S3-only can be a prototype or personal-use SSH security key **if** Secure Boot v2, Flash Encryption, NVS encryption, eFuse read protection, and debug-port lockdown are provisioned. It is **not** equivalent to a certified UKey, hardware vault, or FIDO-certified authenticator, and this document does not claim FIDO certification or tamper-proof security. Any production-grade “UKey/safe/vault” claim requires a certified secure element plus a controlled provisioning ceremony, attestation/certificate strategy, and certification/tamper-resistance validation.

### 4.9 Factory reset, recovery, and debug implications

- **Menu reset credentials:** requires physical confirmation on the LCD (Enter confirms, Esc cancels, timeout cancels). It erases the `fido` namespace (`meta`, `ctr`, `att_key`, `att_cert`, any resident keys) using the NVS namespace erase/key erase APIs, zeroizes RAM copies, and reports success/failure. Old wrapped handles fail because the master key material is gone/rotated; the signature counter resets and the next initialization creates a new attestation identity.
- **Full NVS erase:** `main/mk32_main.c:261-266` currently calls `nvs_flash_erase()` when `nvs_flash_init()` reports `ESP_ERR_NVS_NO_FREE_PAGES`. This wipes **all** NVS data (FIDO state, password vault, keymaps, BLE bonds, WiFi config). Document this as a full factory reset side effect; do not use it as the normal FIDO reset path.
- **Recovery/debug:** disabling download mode and JTAG/USB-JTAG after provisioning means USB/UART flashing may no longer be available; recovery must use signed OTA or a documented production/factory path. Secure Boot key loss or eFuse mistakes can brick devices. Keep development units with debug enabled and separate provisioning images from production images.
- **Key provisioning:** eFuse HMAC/secure-boot/flash-encryption keys are irreversible; back up provisioning artifacts securely and never embed production keys in the repository or firmware binaries.

---

## 5. LCD Menu and Interaction Boundaries

### 5.1 Current UI constraints (verified)

- LCD is 284x76 pixels (`components/display/include/display_hardware_info.h:29-30`).
- The existing password UI uses 1 px outer padding, a 15 px header (title + status cue), and 59 px content with no permanent footer (`components/display/include/password_layout.h:26-38`); Montserrat 8 has a 10 px line height and Montserrat 10 has an 11 px line height (`password_layout.h:6-24`). New FIDO screens must stay within these budgets.
- Menu navigation uses the rotary encoder and Enter/Esc (`components/display/menu_state_machine.c:96-177`); the default menu inactivity timeout is 5 s (`menu_state_machine.c:65`) and can be suspended/resumed (`menu_state_machine.c:241-249`).
- While the menu is active, keyboard input is consumed by the GUI instead of being sent to the host (`components/display/keyboard_gui.c:238-330`; `keyboard_gui_set_input_bypass` at `keyboard_gui.c:332-335`). Secret fields use masked LVGL text areas (`components/display/keyboard_gui_passwords.c:298-317`, `367-380`).
- The main menu tree is built in `components/display/menu_state_machine.c:549-588`; there is no existing FIDO menu.

### 5.2 Menu items

Add a top-level **Security Key** menu (localized English label; icon optional but recommended for visual consistency) with:

1. **Status** — read-only summary:
   - `State: Enabled` or `Disabled`;
   - `Mode: U2F/SSH` (Phase 1) and `CTAP2: Off` (Phase 2: `On/Off`);
   - `Counter: <n>` (non-secret summary; no key handles/private material);
   - `Keys: Non-resident` (Phase 2: resident count if enabled);
   - `Storage: OK` or `Storage error`;
   - `PIN: Off` (Phase 2: `Set`/`Not set`).
2. **Enable / Disable** — logical policy toggle. Because the composite descriptor is static, disabling keeps the HID interface enumerated to avoid composite re-enumeration regressions, but all FIDO `REGISTER`/`AUTHENTICATE`/CTAP requests are rejected with a standard error and no user-presence prompt appears. Status shows `Disabled`. If product requirements demand the interface disappear, that is an open question requiring dynamic re-enumeration design.
3. **Reset Credentials** — destructive confirmation card (`Reset SSH keys?`), Enter confirms, Esc cancels, 10 s timeout; erases the `fido` namespace (including `att_key`/`att_cert`) and resets counter; shows `Credentials reset` or `Reset failed`.
4. **PIN Settings** — Phase 2 only. In Phase 1 it is hidden or shown as disabled/unavailable; no PIN UI is active. When Phase 2 is enabled: set/change PIN, PIN retry/lockout status, clear PIN. PIN entry is local masked input; never host keyboard.

### 5.3 Registration/login confirmation prompts

When a valid U2F `REGISTER` or `AUTHENTICATE` arrives and the device is enabled and storage/counter are usable, show a modal prompt:

- **Header:** `SSH Register` or `SSH Login` (Phase 2 CTAP2: `SSH Register`/`SSH Login` or `Security Key` action).
- **Application identity:** show the first **8 bytes of SHA-256(application/RP ID)** as 16 lowercase hex characters, for example `App 3f2a9c1b7e4d8a20`. For OpenSSH default U2F the application is `ssh:`; for CTAP2 optionally show a sanitized, truncated RP ID string (printable ASCII only, max 15 chars with `..`) in addition to the hash, never user data/secrets. The full 32-byte hash is not shown.
- **Action hint:** `Enter=OK Esc=Cancel` (Montserrat 8, one 14 px line) or a compact 30 px confirmation card matching `password_layout.h` card metrics. No footer.
- **Timeout:** 30 s user-presence window; display status countdown/`Waiting` as space allows. On timeout or Esc, cancel and return the standard U2F/CTAP error; do not sign.
- **Physical confirmation:** Enter key or hardware button (if present; current input path is keyboard Enter/Esc and encoder). Host cannot confirm. On confirm, ensure the next counter value has a persisted exclusive upper bound (persist the next window bound first if needed), issue the value, sign, and send the response.
- **LED/feedback:** LCD is the authoritative feedback surface. An optional non-secret LED indication may use the existing LED subsystem if available, but no LED behavior or hardware change is required by this ADR.

**Error states (shown as a concise inline/status message, not secrets):**

| Error | Display text (examples) | Behavior |
|---|---|---|
| User declined / Esc | `Cancelled` | No signature; return standard cancel/conditions-not-satisfied status |
| Timeout | `Timed out` | No signature; clear prompt |
| Busy | `Busy` | Reject concurrent request with CTAPHID busy error; keep first request |
| Disabled | `Security key off` | Reject request; no prompt |
| No credential / unknown handle | `Unknown key` | Reject authentication; do not reveal crypto details |
| Bad handle/tamper/appId mismatch | `Invalid key` | Reject; zeroize buffers; log only generic error |
| Storage error / NVS full | `Storage error` | Fail closed; no signature; no counter advance |
| Counter exhausted | `Counter full` | Fail closed; require reset/re-enroll |
| PIN required/locked (Phase 2) | `PIN required` / `Locked` | Prompt local PIN or reject per clientPIN retry policy |

### 5.4 State machine

| State | Entry trigger | Actions | Exit transitions |
|---|---|---|---|
| `IDLE` | Boot/reset/response sent | No prompt; CTAPHID idle | On valid `REGISTER`/`AUTHENTICATE` -> `PROMPT_REGISTER`/`PROMPT_AUTH`; disabled/error -> `IDLE` with error |
| `PROMPT_REGISTER` | Valid register request, enabled, storage OK | Suspend 5 s menu timeout; capture local input; release held keyboard keys; show prompt; start 30 s timer | Enter/button -> `CONFIRM`; Esc -> `CANCEL`; 30 s -> `TIMEOUT`; new request -> busy |
| `PROMPT_AUTH` | Valid authenticate request with valid handle, enabled, storage OK | Same as above; show login action/RP hash | Enter/button -> `CONFIRM`; Esc -> `CANCEL`; 30 s -> `TIMEOUT` |
| `CONFIRM` | Local Enter/button | Ensure the next counter value is `< P` with `P` already persisted (persist the next window bound first if needed); issue value; sign; build U2F response; zeroize; send IN response | Response queued/sent -> `IDLE`; storage error -> error then `IDLE` |
| `CANCEL` | Esc/Backspace or host cancel | Abort transaction; zeroize; return cancel status | `IDLE` |
| `TIMEOUT` | 30 s timer expires | Abort; zeroize; return timeout status | `IDLE` |
| `ERROR` | Any validation/storage/crypto failure | Show error briefly; no signature; zeroize | `IDLE` |
| `PIN_ENTRY` (Phase 2) | CTAP2 clientPIN/PIN required | Local masked PIN entry on LCD; retry counter | Success -> prior state; cancel -> `IDLE`; lockout -> `LOCKED` |
| `LOCKED` (Phase 2) | PIN retry limit reached | Reject PIN attempts until policy allows | Policy timeout/reset -> `IDLE` |

### 5.5 Priority, interrupt behavior, and typing coexistence

- A FIDO prompt is modal and takes priority over normal typing. Before entering the prompt, release any held keyboard keys and send a zero keyboard report so the host does not see stuck keys; while the prompt is active, consume all local key events and do not forward keyboard reports to the host.
- Suspend the normal 5 s menu inactivity timeout while the prompt is active (`menu_state_suspend_timeout()`, `menu_state_machine.c:241-244`), and use the prompt’s own 30 s timer. On cancel/timeout/confirm, resume the menu timeout and restore normal typing.
- If the user was already inside the LCD menu, the prompt overlays the current screen; Esc cancels the prompt first and does not navigate the underlying menu. Encoder input is ignored during the prompt; Enter confirms, Esc cancels.
- The existing input capture path checks `menu_state_accept_keys()` (`keyboard_gui.c:250`). The implementation must extend this gate with a FIDO prompt-active check (and route events to the FIDO prompt before menu navigation), so keys never leak to the host while a security prompt is displayed.
- While a password-manager typing job is active, FIDO prompts must either wait for the job to finish or be serialized by a UI mutex; they must not interleave typed password bytes with confirmation handling. Define a single UI input owner.

### 5.6 No key display/export; Phase 2 PIN trust path

- No screen, log, BLE characteristic, web endpoint, or host command may display, export, or type a private key, master key, wrapped handle/attestation plaintext, or PIN. Status shows only state/count/counter.
- **Phase 2 PIN entry:** use the device keyboard matrix and LCD masked textarea (same masked-value pattern as `keyboard_gui_passwords.c:298-317`, `367-380`), with explicit local confirmation. Never accept PIN characters from the host keyboard path; a compromised host keylogger must not see the PIN. CTAP2 clientPIN protocol details (PIN/UV auth protocol, shared secret/ECDH, retry counter, lockout) are specified in the Phase 2 implementation issue and validated against CTAP2 test vectors; Phase 1 has no PIN/UV.
- **Phase 2 clientPIN design-level contract:** the platform and authenticator perform the CTAP2 PIN/UV auth protocol (platform key agreement, encrypted PIN token, per-command PIN token verification); the device stores only a PIN verifier/retry state, never the plaintext PIN. Retry limits and lockout are enforced locally and reported to the host; PIN entry and retry feedback are local to the LCD/keyboard matrix.
- **Factory-reset confirmation:** two-step confirmation card on the LCD with Enter/Esc and timeout; no reset via host/BLE command without physical confirmation.

### 5.7 Readability and integration

- Reuse the existing 15 px header + 59 px content layout and Montserrat 8/10 metrics from `password_layout.h`; add static asserts for any new FIDO layout constants so text lines fit with vertical padding. Avoid fonts larger than the existing 11 px line height in 15 px header.
- Use high-contrast colors matching the existing UI (`0x202020`/white/`0x0080FF` focus style in `keyboard_gui_passwords.c`), concise text, and explicit text labels (not color alone) for Enabled/Disabled/Error.
- Add the Security Key menu item in `menu_setup_tree()` following existing `menu_item_create`/`menu_item_add_child` patterns; implement GUI handlers under `components/display` and keep all existing menu behavior unchanged in this issue. No implementation or UI changes are part of this ADR.

---

## 6. Testing and Acceptance

### 6.1 OpenSSH command and OS matrix

Minimum versions are **validation targets**, not verified claims; record exact versions in test evidence. OpenSSH 8.2 introduced FIDO/U2F `ecdsa-sk`/`ed25519-sk` support; `ed25519-sk` additionally depends on the authenticator and SK provider supporting EdDSA/CTAP2. `ssh-add`/agent behavior for SK keys also depends on OpenSSH build/provider.

| Phase | Command / scenario | Expected device UI / protocol | Expected host result | Evidence required |
|---|---|---|---|---|
| 1 | `ssh-keygen -t ecdsa-sk -f ~/.ssh/id_ecdsa_sk` | U2F `REGISTER`; LCD `SSH Register`, 8-byte `SHA256("ssh:")` prefix; Enter confirms | Private key file `sk-ecdsa-sha2-nistp256@openssh.com` created; public key available via `ssh-keygen -y -f` | Command transcript, `ssh-keygen -l`, LCD photo/screenshot |
| 1 | `ssh -i ~/.ssh/id_ecdsa_sk user@host` | U2F `AUTHENTICATE`; LCD `SSH Login`, same RP hash prefix; Enter confirms | SSH login succeeds; `ssh -vvv` shows SK provider used | Server/auth logs, client `-vvv`, LCD capture |
| 1 | `ssh-add ~/.ssh/id_ecdsa_sk`, `ssh-add -l`, `ssh user@host` | U2F authenticate on each use; agent holds public/handle metadata, not private key | Key listed in agent; login succeeds; touch prompt per use | `ssh-add -l`, agent logs, LCD capture |
| 1 | `ssh-keygen -y -f`, `ssh-keygen -l -f` | No user presence (public-key operations) | Public key/fingerprint matches; no private key output | Output transcript |
| 1 | Esc cancel and 30 s timeout during register/login | Prompt cancels/times out; no signature | OpenSSH reports operation failed/cancelled; no key created/login | Client stderr, LCD capture |
| 2 | `ssh-keygen -t ed25519-sk -f ~/.ssh/id_ed25519_sk` | CTAP2 makeCredential + UP; LCD prompt | `sk-ssh-ed25519@openssh.com` key created (requires CTAP2/EdDSA support) | Transcript, `ssh-keygen -l`, LCD capture |
| 2 | `ssh -i ~/.ssh/id_ed25519_sk user@host`, `ssh-add` | CTAP2 getAssertion + UP; optional PIN/UV | Login succeeds | Transcript, `-vvv`, LCD capture |
| 2 | `hmac-secret` / PIN/UV scenarios | CTAP2 extension/clientPIN; local masked PIN entry | Passes CTAP2 tool vectors and OpenSSH scenario where supported | CTAP2 tool output, transcripts |

**OS/provider notes:**

- **Linux:** Test a named distribution and OpenSSH >= 8.2 built with libfido2 (`ssh -V`, provider path). Verify `fido2-token -L`/`fido2-cred` see the device. Confirm `SSH_SK_PROVIDER` behavior (unset default vs explicit provider path) and record results.
- **macOS:** Test named macOS version and its OpenSSH build; verify IOHID/IOKit binding and `libfido2` provider. If the system OpenSSH lacks SK support, test Homebrew OpenSSH with libfido2 and record it as a separate row; do not assume system support.
- **Windows:** Windows 10/11 with a named Win32-OpenSSH build; SK support is version/build-dependent and must be proven, not assumed. If Win32-OpenSSH lacks SK support, test MSYS2/Git Bash OpenSSH built with libfido2 as the documented fallback. Verify Windows HID/HIDAPI binding and Device Manager enumeration; do not require WinUSB.
- Record exact OS, OpenSSH version, libfido2 version, provider, and HID backend in every row.

### 6.2 USB structure and descriptor tests

- **Linux:** `lsusb -v -d <VID>:<PID>` and `lsusb -t`; parse configuration descriptor: `bNumInterfaces=3`, `wTotalLength=91`, interface 2 class 3/subclass 0/protocol 0, endpoints `0x01` OUT and `0x81` IN interrupt 64 bytes interval 1, HID report descriptor length 34; verify interfaces 0/1 remain 0x83/0x84 16 bytes interval 10 with report lengths 65/189.
- **Report descriptor:** read sysfs `report_descriptor`/hidraw descriptor and verify FIDO usage page `0xF1D0`, usage `0x01`, data in `0x20`, data out `0x21`, 64-byte reports, no report ID; verify boot keyboard descriptor has no report ID and composite has report IDs 1, 5, 2.
- **Windows:** Device Manager shows three HID interfaces; FIDO interface usage page matches; no unknown devices; `libfido2`/OpenSSH can open it.
- **macOS:** `system_profiler SPUSBDataType`, `ioreg -p IOUSB -l`; `fido2-token -L` lists the token; no kernel extension required.
- **Hot-plug/reboot:** enumerate after cold boot, USB replug, hub, suspend/resume; no stuck keys; keyboard/mouse continue working during and after FIDO transactions.
- **Concurrent typing:** while holding/releasing keyboard keys and sending NKRO/mouse reports, execute FIDO CTAPHID transactions; verify no report corruption or endpoint stalls.
- **Boot protocol:** send SET_PROTOCOL to interface 0, verify boot keyboard reports remain 8-byte/no report ID and FIDO protocol does not change keyboard mode; SET_PROTOCOL to interface 1/2 must not corrupt keyboard state.
- **Descriptor unit test:** host test compiles descriptor arrays and asserts exact lengths/bytes (9/25/25/32, total 91, report sizes 65/189/34, endpoint addresses/sizes/intervals) so regressions fail in CI.

### 6.3 CTAPHID and U2F protocol tests

- **CTAPHID framing:** 64-byte packets; bytes 0–3 `CID` (network/big-endian 4-byte channel identifier), byte 4 `CMD`, bytes 5–6 `BCNTH`/`BCNTL` (16-bit big-endian count, max 7609), bytes 7–63 up to 57 data bytes; continuation packets: `CID` (4), `SEQ` (1; `0x00` first/only, `0x01..0x7F`, MSB reserved and must be 0), bytes 5–63 up to 59 data bytes; zero-padding ignored beyond `BCNT`/payload end; broadcast CID `0xFFFFFFFF` INIT allocates channel and returns the new CID bytes; INIT returns protocol version, device version, capabilities, 8-byte nonce; PING echoes up to max payload; MSG fragmentation/reassembly requires sequential `SEQ` starting at 0 and supports the 7609-byte maximum; CTAPHID errors use initiation packet `CMD=0xBF` with BCNT=1; channel timeout; invalid CID/command/BCNT/sequence/SEQ-MSB errors; busy handling for concurrent channels; KEEPALIVE during user presence; malformed/oversized frames.
- **U2F APDU:** `VERSION` (`INS=0x03`) returns `U2F_V2`; `REGISTER` (`INS=0x01`) returns reserved byte, uncompressed P-256 public key, key handle, the per-device self-signed DER attestation certificate, and a signature made with the attestation private key; `AUTHENTICATE` (`INS=0x02`) validates key handle, requires user presence, issues the next counter value under the persisted-bound invariant, returns user-presence byte, 4-byte big-endian counter, DER ECDSA signature; verify signatures over the exact U2F signed messages with an independent host verifier (Python/OpenSSL/mbedTLS).
- **Attestation tests:** parse the returned DER as X.509 v3; verify subject==issuer, serial nonzero/random, fixed validity `2026-01-01`–`2046-01-01`, ECDSA P-256/SHA-256 self-signature using the certificate public key; verify the U2F registration signature with the certificate public key; verify DER size ≤ 640 bytes; verify first init creates key/cert, reboot/re-REGISTER returns the same certificate, credential reset generates a new key/cert, and missing/corrupt `att_key`/`att_cert` under initialized `meta` fails closed.
- **Key handle tests:** tamper magic/version/flags/nonce/ciphertext/tag; wrong appId hash; handle from another device/master key; truncated/oversized handles; ensure fail closed and no signature.
- **Replay/rollback tests:** replay an old key handle after reset or on another device (must fail); restore an older flash/NVS snapshot and verify documented counter-rollback residual risk and server-side detection expectations.
- **Counter tests:** first authentication persists exclusive bound `P` before any value `< P` is issued; values increase monotonically within `[B, P)`; window exhaustion persists `P' = P + 256` before using `[P, P')`; power loss anywhere inside a window resumes exactly at the persisted `P` (never reissues values below `P`); repeated reboots resume at persisted `P` and persist a new bound before issuing new-window values; NVS write/commit failure before persist fails closed; exhaustion at the last aligned window: with persisted `P = 0xFFFFFF00` (window `[0xFFFFFE00, 0xFFFFFF00)`), the device issues at most `0xFFFFFEFF`, the next reservation `P' = 0x100000000 > 0xFFFFFFFF` fails closed, persisted `P` stays `0xFFFFFF00`, and the counter never wraps; factory reset invalidates handles and resets counter.
- **Timeout/cancel tests:** Esc and 30 s timeout during register/auth; verify no signature, no counter advance beyond reservation policy, and host sees standard failure; verify UI capture releases and keyboard typing resumes.
- **Multiple keys/hosts:** create keys with two different application/RP IDs and hosts; authenticate each independently; concurrent channels serialize correctly.
- **Test vectors:** fixed-seed host unit tests for key-handle wrap/unwrap, attestation key/cert generation (using mbedTLS X.509 writer), and U2F response construction; deterministic ECDSA test vector; independent signature verification; negative tests for malformed APDU/CTAPHID inputs and invalid/corrupt attestation blobs.

### 6.4 Security, storage, reset, and compatibility tests

- **Hardening enforcement:** verify Secure Boot v2 rejects unsigned bootloader/app; Flash Encryption release build prevents plaintext flash readout; NVS encryption makes NVS dump unreadable; HMAC-based NVS key/eFuse read protection works; debug lockdown disables JTAG/USB-JTAG/download mode as configured; negative test that a development build is clearly identified and not accepted as production evidence.
- **Storage tests:** NVS full (`ESP_ERR_NVS_NOT_ENOUGH_SPACE`) surfaces as storage error, no signature; corrupt `fido/meta`/`ctr`/`att_key`/`att_cert` fails closed; first-init power loss before `meta` commit retries init cleanly, while missing/corrupt attestation after initialized `meta` fails closed until reset; namespace isolation (`fido` reset does not erase `pwvault`, keymaps, BLE bonds); power loss during provisioning/first enable/persist recovers safely without reissuing a value below persisted `P` or exposing keys.
- **Reset tests:** menu reset requires physical confirmation; Esc/timeout cancels; reset wipes `fido` namespace (`meta`, `ctr`, `att_key`, `att_cert`); old handles fail; next initialization generates a new master key and attestation identity; full `nvs_flash_erase` path documented and tested.
- **Fault/negative inputs:** malformed CTAPHID lengths/sequences, oversized reports, invalid U2F parameters, short APDUs, repeated busy requests, host SET_REPORT/SET_PROTOCOL abuse; ensure no crash, no secret leak, keyboard unaffected.
- **OTA tests:** signed OTA update preserves `fido` credentials/counter/attestation identity; unsigned OTA rejected when Secure Boot enabled; rollback policy tested if enabled.
- **Compatibility matrix (to be filled with evidence):**

| OS | OpenSSH / provider | Phase 1 `ecdsa-sk` | Phase 2 `ed25519-sk` | PIN/UV | USB enumeration | Notes |
|---|---|---|---|---|---|---|
| Linux (named distro/version) | OpenSSH version + libfido2 | Pending | Pending | Pending | Pending | Record provider/`ssh -V` |
| macOS (named version) | System or Homebrew OpenSSH | Pending | Pending | Pending | Pending | Record IOHID/provider |
| Windows 10/11 (named build) | Win32-OpenSSH or MSYS2 OpenSSH | Pending | Pending | Pending | Pending | Do not assume SK support |

**Known non-goals:** browser WebAuthn, BLE FIDO2, FIDO certification, attestation chains, private-key export/backup, secure element implementation, and full FIDO2 conformance.

### 6.5 Evidence and acceptance gates

- CI can cover pure host tests (descriptor byte math, CTAPHID framing/byte order, APDU parsing, key-handle crypto, attestation certificate generation/parsing/verification, counter bound policy, UI state machine) and static checks.
- Hardware-in-the-loop/manual evidence is required for USB enumeration across OSes, OpenSSH commands, suspend/resume, power-loss persistence, Secure Boot/Flash Encryption/NVS encryption, and debug lockdown. Record command output, logs, screenshots/photos, and exact versions; do not report inferred or fabricated E2E results.
- Map each test item above to Phase 1/Phase 2 exit criteria in Section 2; Phase 2 rows remain pending until Phase 2 is approved.

---

## 7. Subtask Decomposition for Implementation

Each workstream below can become an issue without oral assumptions.

### 7.1 Workstream A — USB composite descriptor + CTAPHID transport

- **Scope:** add `ITF_NUM_FIDO=2`, `ITF_NUM_TOTAL=3`, `FIDO_EPSIZE=64`, EP1 OUT/IN (`0x01`/`0x81`), `TUD_HID_INOUT_DESCRIPTOR`, 34-byte FIDO report descriptor, `TUSB_DESC_TOTAL_LEN=91`, `CONFIG_TINYUSB_HID_COUNT=3`; route TinyUSB callbacks; implement CTAPHID framing/channel state in a new component (for example `components/fido`).
- **Interfaces/contracts:**
  - HID IN/OUT report = exactly 64 bytes, report ID 0, no prefix; OUT callback receives `HID_REPORT_TYPE_OUTPUT` on `ITF_NUM_FIDO`.
  - CTAPHID packet: bytes 0–3 `CID` (network/big-endian 4-byte channel ID; `0xFFFFFFFF` broadcast for `INIT`; `INIT` response returns the allocated CID bytes, reused unchanged); byte 4 `CMD`; bytes 5–6 `BCNTH`/`BCNTL` (16-bit big-endian `BCNT`, max 7609); bytes 7–63 `DATA` up to 57 bytes. Continuation packet: `CID` (4 bytes), byte 4 `SEQ` (`0x00` first/only, `0x01..0x7F` subsequent; MSB `0x80` reserved and rejected if set), bytes 5–63 up to 59 data bytes. Short packets are zero-padded to 64 bytes and padding beyond `BCNT`/message end is ignored. CTAPHID errors use initiation packet `CMD=0xBF` with a 1-byte payload; the `SEQ` MSB is not used for errors/control. Commands: `PING=0x81`, `MSG=0x83`, `INIT=0x86`, `WINK=0x88`, `CBOR=0x90`, `ERROR=0xBF`, `KEEPALIVE=0xBB`; errors per CTAPHID spec (invalid command/parameter/length/sequence, message timeout, channel busy, invalid channel, other).
  - Single outstanding message per channel; bounded reassembly buffer; channel timeout; cancel on USB suspend.
  - Expose a transport API to the U2F/CTAP layer: send message, receive message callback, user-presence keepalive, error response.
- **Dependencies/order:** can start first; descriptor changes and callback guards must land before U2F integration. Coordinate with `tests/check_static.py:3403` update.
- **Risks:** TinyUSB HID callback instance/interface confusion; keyboard LED callback misrouting; IN endpoint count; `bInterval`/enumeration differences; RAM for max message; CTAPHID byte-order/padding/sequence mistakes.
- **Definition of done:** descriptor unit test + real enumeration on Linux/macOS/Windows; CTAPHID INIT/PING/MSG/error/channel tests pass with big-endian `BCNTH`/`BCNTL`, continuation `SEQ` rules, and zero-padding validation; existing keyboard/NKRO/mouse/boot tests unchanged; suspend/resume test passes.

### 7.2 Workstream B — U2F/CTAP1 credential engine

- **Scope:** pure C (host-testable) U2F APDU parser/responder, P-256 credential key generation/signing, 64-byte key-handle wrap/unwrap, per-device P-256 attestation key/certificate handling and DER serialization, user-presence request API, persisted-bound counter interface, standard status words, OpenSSH `ssh:` application handling.
- **Interfaces/contracts:**
  - `u2f_process_apdu(req, len, ctx) -> response/status`; supports `INS_REGISTER=0x01`, `INS_AUTHENTICATE=0x02`, `INS_VERSION=0x03`; APDU `CLA=0x00`, standard P1/P2, `Lc`/`Le` validation. `REGISTER` signs with the attestation private key and returns the stored self-signed DER certificate.
  - `fido_key_handle_wrap(K_master, appIdHash, flags, d, out_64)` / `unwrap` using HMAC-SHA256-derived `K_wrap` and AES-256-GCM; AAD `"FK"||ver||flags||appIdHash`.
  - `fido_attest_generate()` / `fido_attest_get_cert_der()` / `fido_attest_sign()` using mbedTLS ECP, X.509 writer (`mbedtls_x509write_crt_*`, DER output), and PK/ASN.1 writers for the certificate/SPKI; fixed subject/issuer, random 64-bit serial, fixed validity 2026-01-01–2046-01-01, BasicConstraints `CA:FALSE`, KeyUsage `digitalSignature`, ECDSA P-256/SHA-256; enforce `FIDO_ATT_CERT_MAX=640`; export the raw 32-byte big-endian private scalar (`mbedtls_ecp_export()` + `mbedtls_mpi_write_binary()` or `mbedtls_ecp_write_key_ext()`) and wrap it into `att_key` (AES-256-GCM/HMAC-SHA256 with AAD `"FA"||ver||flags`) and store cert DER in `att_cert` via Workstream C.
  - `fido_counter_init()` loads persisted exclusive bound `P` and resumes exactly at `P`; `fido_counter_next(uint32_t *value)` may return a value only when a persisted bound `P > value` is already committed, atomically persisting the next bound `P' = P + 256` (only if `P' <= 0xFFFFFFFF`, bounds stay 256-aligned) before returning any value in a new window; at persisted `P = 0xFFFFFF00`, values through `0xFFFFFEFF` may be issued and the next reservation fails closed, so `fido_counter_exhausted()` reports exhaustion; no API may return a next value without a committed persisted bound. `fido_ui_request_presence(kind, appIdHash, timeout_ms)`; `fido_storage_load/save/reset`.
  - Deterministic test vectors and independent signature verification.
- **Dependencies/order:** can be developed/tested on host in parallel with Workstream A; attestation storage/provisioning contract depends on Workstream C; integrates with A for transport and D (UI) for presence.
- **Risks:** U2F signed-message format mistakes, DER signature encoding, P-256 stack/time, counter bound atomicity, key-handle format drift, X.509 DER size/field/validity compatibility, first-init partial state.
- **Definition of done:** host unit tests for register/auth/version, attestation DER parse/self-signature/validity, first-init/reset/corrupt-attestation behavior, tamper/appId/counter-bound/timeout/negative vectors pass; OpenSSH `ecdsa-sk` works through transport + UI on Linux/macOS; no secrets in logs.

### 7.3 Workstream C — NVS/security provisioning, reset, and OTA interaction

- **Scope:** `fido` NVS namespace API, master-key provisioning (NVS-encrypted prototype vs eFuse HMAC hardened), `att_key`/`att_cert` storage and atomic first-init ordering, NVS encryption configuration/partition decision, Secure Boot v2/Flash Encryption/eFuse lockdown build configuration, provisioning ceremony documentation, factory reset, OTA compatibility.
- **Interfaces/contracts:**
  - Storage API: `fido_store_init()`, `fido_meta_read/write()`, `fido_counter_load_bound()/fido_counter_commit_bound(uint32_t P)`, `fido_att_key_read/write()`, `fido_att_cert_read/write()`, `fido_reset_namespace()`, `fido_enabled_get/set()`, status query; returns explicit storage/full/corrupt errors; never logs key material. `fido_counter_commit_bound(P)` rejects unaligned or overflowing reservations (must be 256-aligned and `<= 0xFFFFFF00`; larger aligned bounds exceed 32-bit `0xFFFFFFFF` and fail closed).
  - First-init contract (single lock): write `att_key` (wrapped raw 32-byte big-endian scalar, 64 B total), `att_cert` (DER ≤ 640 B), and initial `ctr` (`P = 256`) before committing `meta` with initialized flag; retry on power loss before `meta`; fail closed on missing/corrupt attestation after initialized `meta` until credential reset.
  - X.509 build contract: compile-time assert `MBEDTLS_X509_CRT_WRITE_C`, `MBEDTLS_X509_CREATE_C`, `MBEDTLS_ASN1_WRITE_C`, `MBEDTLS_PK_WRITE_C` (defined in ESP-IDF 5.4.x, verified against ESP-IDF 5.4.3 in the project's fork tree, `esp_config.h`; no Kconfig symbols for them in this IDF version; enable equivalent `CONFIG_MBEDTLS_*` options if a resolved IDF exposes toggles) and verify `FIDO_ATT_CERT_MAX=640`.
  - Provisioning build matrix: development (debug open) vs hardened (Secure Boot v2 + Flash Encryption release + NVS encryption + eFuse read protection/JTAG/download lockdown).
  - Partition decision: HMAC-based NVS encryption preferred to avoid `nvs_keys` partition; document fallback `nvs_keys` layout change + full reflash if chosen.
  - Reset contract: erase only `fido` namespace (`meta`, `ctr`, `att_key`, `att_cert`, resident keys), invalidate handles/counter/attestation; full `nvs_flash_erase` documented as whole-device reset.
- **Dependencies/order:** storage API needed by B; hardened build/provisioning can proceed in parallel but gates production acceptance. Partition/static-check changes are separate implementation PRs.
- **Risks:** irreversible eFuse bricking; NVS capacity (~1 KiB Phase 1 footprint plus existing data); encryption key loss; partial first-init state; X.509 writer availability/config drift; OTA image signing/provisioning; debug lockdown recovery.
- **Definition of done:** storage/reset/negative tests pass including first-init power loss before/after `meta`, corrupt/missing attestation fail-closed, and measured ~1 KiB NVS usage; hardened build enforces all security features; provisioning ceremony dry-run on dev hardware recorded; OTA signed-update test preserves credentials/attestation; no production keys in repo.

### 7.4 Workstream D — LCD/menu and prompt UI

- **Scope:** add Security Key menu items (Status, Enable/Disable, Reset Credentials, Phase 2 PIN Settings), modal registration/login prompt, error/timeout/cancel handling, input capture/suppression, layout/static asserts within 284x76, Phase 2 masked PIN screen.
- **Interfaces/contracts:**
  - UI event API: `fido_ui_prompt(kind, appIdHash, timeout_ms) -> confirmed/cancelled/timeout/error`; `fido_ui_status()`; modal capture flag checked by `keyboard_gui_handle_key_input`.
  - Screen content: 8-byte SHA-256 RP/app prefix hex (16 chars), action label, Enter/Esc; no private key/handle; error messages per Section 5.3.
  - Timeout ownership: suspend 5 s menu timeout, use 30 s prompt timer (10 s reset confirmation); release held keys/zero report before prompt; restore after.
- **Dependencies/order:** can scaffold in parallel with A/B; needs B’s presence API contract and C’s status/reset API; integrate before Phase 1 E2E.
- **Risks:** input capture regression while typing; menu timeout conflicts; layout overflow on 284x76; password typing job concurrency.
- **Definition of done:** host/UI state-machine tests, layout static asserts, manual LCD verification for prompt/error/timeout/disable/reset; keyboard typing and menu navigation regressions pass; no secrets displayed.

### 7.5 Workstream E — CTAP2 Phase 2

- **Scope:** CTAPHID_CBOR, CBOR parser/encoder, `authenticatorMakeCredential`/`authenticatorGetAssertion`, `hmac-secret`, `ed25519-sk` support decision, optional clientPIN/PIN/UV with local masked entry, resident keys if approved.
- **Interfaces/contracts:**
  - CBOR command/response layer over CTAPHID MSG/CBOR; CTAP2 status codes; PIN/UV auth protocol; retry counter/lockout.
  - Key storage contract for resident keys; NVS resize/partition decision; per-credential counter policy.
  - EdDSA support: either on-chip implementation (if acceptable security) or secure element; must be validated with OpenSSH/libfido2 target versions.
- **Dependencies/order:** starts only after Phase 1 exit and NVS/PIN/EdDSA decisions; reuses A transport, C storage, D UI.
- **Risks:** CBOR parsing bugs, RAM (no PSRAM), PIN protocol mistakes, resident-key capacity, OpenSSH/platform EdDSA support.
- **Definition of done:** CTAP2 vectors, PIN/UV/lockout tests, hmac-secret/ed25519-sk OpenSSH matrix, resident-key persistence (if enabled), security tests.

### 7.6 Workstream F — Test harness, CI, and E2E evidence

- **Scope:** host unit tests (descriptor math, CTAPHID byte order/framing, U2F, key-handle crypto, attestation cert generation/parsing/self-signature, counter bound policy, UI state machine), static checks, HID descriptor parser, HIL/manual test procedures, OpenSSH OS matrix, security/provisioning tests.
- **Interfaces/contracts:** deterministic host tests compiled with `make -C tests` style; no hardware-dependent assertions in unit tests; HIL scripts/tools record exact versions/logs; evidence template for Phase 1/Phase 2 gates.
- **Dependencies/order:** descriptor/CTAPHID/U2F unit tests can start with A/B; HIL/E2E after integration; security tests after C; Phase 2 tests after E.
- **Risks:** false confidence from host mocks; OS-specific provider differences; missing hardware evidence; flaky USB timing.
- **Definition of done:** CI green for host/static tests; Phase 1/2 acceptance evidence recorded (no fabricated results); regressions covered for keyboard/NKRO/mouse/boot protocol; documented known non-goals.

---

## 8. Open Questions, Risks, Alternatives, and References

### 8.1 Open questions / product decisions

1. **NVS capacity and resident keys:** Is Phase 2 resident-key support required? If yes, approve enlarging `nvs` or adding a dedicated FIDO partition, update `partitions.csv`, `tests/check_static.py`, and document full-reflash migration.
2. **External secure element for production:** Is a certified secure element (ATECC608B/SE050/ST33/OPTIGA) required for the product claim, or is ESP32-S3-only explicitly prototype/personal-use only? Which part meets EdDSA/attestation/availability requirements?
3. **NVS encryption scheme:** HMAC-based (eFuse HMAC key, no `nvs_keys` partition) vs flash-encryption key-partition (`nvs_keys` partition + partition layout change). Confirm against the resolved ESP-IDF version and provisioning tooling.
4. **Master key storage:** eFuse HMAC-derived master key (hardened) vs NVS-encrypted random master key (prototype). Define key rotation/reset semantics.
5. **Counter policy:** The Phase 1 invariant is decided (persisted exclusive upper bound `P`, window size 256, fail-closed at the maximum aligned bound `P = 0xFFFFFF00`, largest emittable value `0xFFFFFEFF`); remaining decisions are the optimal window size for wear/performance, server-side rollback expectations, and whether Phase 2 resident credentials need per-credential counters.
6. **Attestation (Phase 1 decision closed):** Phase 1 uses an on-device per-device P-256 attestation key and self-signed X.509 v3 certificate stored in `fido/att_key`/`fido/att_cert`, returned as DER in `REGISTER`, with fixed validity 2026–2046 and no certificate chain. Remaining open questions are Phase 2/production attestation chains, batch attestation/privacy policy, vendor provisioning, and FIDO certification.
7. **PIN/UV policy:** Phase 2 clientPIN retry limit, lockout duration, PIN length/Unicode rules, and whether UV (built-in user verification) is in scope. Confirm CTAP2 protocol details.
8. **`ed25519-sk` / `hmac-secret`:** Confirm exact OpenSSH/libfido2/authenticator behavior on target OS versions; decide on-chip EdDSA vs secure element.
9. **Windows/macOS minimum versions:** Which named OS/OpenSSH builds are supported? Is MSYS2/Git Bash fallback acceptable on Windows? Record in acceptance matrix.
10. **FIDO endpoint interval:** 1 ms proposed; validate enumeration/power/host compatibility and whether 5 ms is preferable.
11. **TinyUSB version and descriptor macro:** Resolve `esp_tinyusb ^1.4.4` to a concrete version; verify `TUD_HID_INOUT_DESCRIPTOR` and HID report descriptor behavior; decide literal descriptor vs macro.
12. **Disabled state visibility:** Should “Disable” keep the HID interface enumerated (logical policy, proposed) or trigger USB re-enumeration so the FIDO interface disappears? Re-enumeration affects keyboard connectivity and requires a dynamic descriptor design.
13. **Factory reset semantics:** Phase 1 design erases only the `fido` namespace (including `meta`, `ctr`, `att_key`, `att_cert`) and re-initializes on next use. Remaining product question: should any menu action also erase all NVS/credentials, and how should servers handle counter reset and old public keys?
14. **Product identity:** Current TinyUSB defaults use Espressif VID/PID and generic strings (`sdkconfig:2616-2621`). Define production VID/PID/strings and ensure no false FIDO certification claims.
15. **OTA security:** Require signed OTA + rollback protection? Current OTA handler has no app-level signature check and rollback flags are off; confirm production policy.

### 8.2 Risks

- ESP32-S3-only has no secure element: physical/fault/side-channel attacks and flash/NVS rollback remain residual risks even with Secure Boot/Flash Encryption/NVS encryption.
- Debug lockdown/eFuse provisioning is irreversible and can brick development or recovery paths; test on sacrificial units first.
- NVS is small (16 KiB) and shared; Phase 1 adds about 1 KiB of `fido` entries (including the 640 B attestation certificate cap), and Phase 2 resident keys or large vault usage can exhaust it.
- TinyUSB callback changes risk keyboard LED/protocol regressions if instance/interface checks are incomplete.
- X.509 certificate writer availability/config depends on the resolved ESP-IDF/mbedTLS package; compile-time assertions and host tests are required.
- OpenSSH SK provider support varies by OS/build; Windows/macOS may require specific builds.
- No PSRAM; CTAPHID/CBOR buffers must be bounded and checked.
- FIDO certification/attestation chains are not achieved by this design; the Phase 1 self-signed certificate attests only to this device’s generated key and does not establish vendor trust. Marketing/product claims must stay within prototype/personal-use wording unless certification work is funded.

### 8.3 Alternatives summary

| Alternative | Tradeoff | Decision |
|---|---|---|
| Type private key to host | Exposes key, no user presence/counter, violates security boundary | Rejected |
| BLE FIDO2 | Extra transport/security surface, limited OpenSSH desktop support | Out of scope |
| Resident keys in Phase 1 | More NVS, partition resize, more scope | Deferred to Phase 2 |
| Server-side key-handle reference | Device stores per-key record; capacity limits | Rejected for Phase 1; resident keys Phase 2 |
| Counter inside key handle | U2F authentication does not return updated handle | Rejected; NVS global counter |
| EP5 IN/OUT pair | Also within the 7-endpoint / 5-IN count budget, but higher-numbered than needed; EP1 OUT/IN is the conservative low-numbered free pair | Rejected; EP1 pair chosen |
| Provisioned attestation key/cert during production ceremony | Allows vendor-controlled certificate chain, but requires per-device provisioning tooling/storage beyond Phase 1; on-device self-signed chosen for Phase 1 | Deferred to production/Phase 2 |
| External SE now | Better tamper resistance/attestation, higher BOM/driver/cert effort | Deferred; required for production UKey claim |
| Disable by re-enumeration | Interface disappears but risks keyboard disconnect/descriptor complexity | Open question; logical disable proposed |

### 8.4 References

- FIDO Alliance: FIDO U2F Raw Message Formats; FIDO U2F HID Protocol; FIDO Client to Authenticator Protocol (CTAP) 2.0/2.1 (CTAPHID, CBOR, clientPIN); FIDO HID Device Specification; USB HID 1.11.
- OpenSSH: `PROTOCOL.u2f`, `ssh-sk-api`, `ssh-keygen(1)`, `ssh-add(1)`, `ssh(1)` documentation for SK keys and `SSH_SK_PROVIDER`.
- libfido2 documentation and tools (`fido2-token`, `fido2-cred`, `fido2-assert`) for protocol testing.
- ESP-IDF documentation: Secure Boot v2, Flash Encryption, NVS Encryption (HMAC-based and flash-encryption key-partition schemes), eFuse, OTA, USB OTG/TinyUSB; mbedTLS documentation for X.509 certificate writing (`mbedtls_x509write_crt_*`), PK/ASN.1 writing for certificates/SPKI, ECP/P-256 scalar export (`mbedtls_ecp_export`, `mbedtls_mpi_write_binary`, `mbedtls_ecp_write_key_ext`), and ECP/P-256; component headers inspected from the Espressif Component Manager cache (`espressif__tinyusb_0.21.0~6`, `espressif__esp_tinyusb_1.7.6~2`).
- Repository files:
  - `components/hid_desc/include/hid_desc.h`, `components/hid_desc/hid_desc.c`, `components/hid_desc/CMakeLists.txt`
  - `components/tmk_core/common/report.h`, `components/tmk_core/common/esp32s3/keyboard_report.c`
  - `components/password_manager/include/password_vault.h`, `components/password_manager/include/password_policy.h`, `components/password_manager/password_manager.c`, `components/password_manager/password_crypto_mbedtls.c`
  - `components/display/include/display_hardware_info.h`, `components/display/include/password_layout.h`, `components/display/menu_state_machine.c`, `components/display/keyboard_gui.c`, `components/display/keyboard_gui_passwords.c`
  - `components/web/keymap_server.c`
  - `main/mk32_main.c`, `main/idf_component.yml`, `sdkconfig`, `sdkconfig.defaults`, `partitions.csv`, `README.md`
  - `tests/check_static.py`, `tests/Makefile`
