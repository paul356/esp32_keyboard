#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "hid_desc.h"
#include "fido_usb.h"
#include "keycode_config.h"
#include "report.h"
#include "tinyusb.h"

static int failures;

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                     \
        }                                                                   \
    } while (0)

keymap_config_t keymap_config;

static const uint8_t *s_config_desc;

int tinyusb_driver_install(const tinyusb_config_t *cfg)
{
    if (cfg != NULL) {
        s_config_desc = (const uint8_t *)cfg->configuration_descriptor;
    }
    return 0;
}

static int s_fido_rx_calls;
static uint16_t s_fido_rx_len;
static uint8_t s_fido_rx_buf[64];
static int s_fido_tx_complete_calls;
static int s_fido_tx_failed_calls;
static int s_fido_reset_calls;

void fido_usb_receive(const uint8_t *report, uint16_t len)
{
    s_fido_rx_calls++;
    s_fido_rx_len = len;
    if (report != NULL && len <= sizeof(s_fido_rx_buf)) {
        memcpy(s_fido_rx_buf, report, len);
    }
}

void fido_usb_tx_complete(void)
{
    s_fido_tx_complete_calls++;
}

void fido_usb_tx_failed(void)
{
    s_fido_tx_failed_calls++;
}

void fido_usb_reset(void)
{
    s_fido_reset_calls++;
}

extern uint8_t const desc_hid_report[189];
extern uint8_t const desc_boot_report[65];
extern uint8_t const desc_fido_report[34];

typedef struct {
    uint16_t usage_page;
    uint16_t usage;
    uint8_t report_id;
    bool saw_report_id;
    uint32_t input_bits;
    uint32_t output_bits;
} top_collection_t;

/* Minimal HID report-descriptor item scanner used to validate the production
 * descriptor bytes without duplicating firmware construction logic. */
static int parse_top_collections(const uint8_t *desc, size_t len, top_collection_t *out, int max_out,
                                  size_t *consumed, bool stop_after_first)
{
    uint32_t usage_page = 0;
    uint32_t usage = 0;
    uint32_t report_size = 0;
    uint32_t report_count = 0;
    int depth = 0;
    int count = 0;
    size_t i = 0;

    while (i < len) {
        uint8_t prefix = desc[i++];
        if (prefix == 0xFE) {
            if (i + 2 > len) {
                return -1;
            }
            uint8_t data_size = desc[i++];
            i++;
            if (i + data_size > len) {
                return -1;
            }
            i += data_size;
            continue;
        }

        uint8_t size = prefix & 0x03;
        if (size == 3) {
            size = 4;
        }
        if (i + size > len) {
            return -1;
        }
        uint32_t value = 0;
        for (uint8_t b = 0; b < size; b++) {
            value |= (uint32_t)desc[i + b] << (8 * b);
        }
        i += size;

        uint8_t type = (prefix >> 2) & 0x03;
        uint8_t tag = prefix >> 4;

        if (type == 1) { /* Global */
            if (tag == 0) {
                usage_page = value;
            } else if (tag == 7) {
                report_size = value;
            } else if (tag == 8 && depth == 1 && count < max_out) {
                out[count].report_id = (uint8_t)value;
                out[count].saw_report_id = true;
            } else if (tag == 9) {
                report_count = value;
            }
        } else if (type == 2) { /* Local */
            if (tag == 0) {
                usage = value;
            }
        } else if (type == 0) { /* Main */
            if (tag == 10) { /* Collection */
                if (depth == 0) {
                    if (count >= max_out) {
                        return -1;
                    }
                    memset(&out[count], 0, sizeof(out[count]));
                    out[count].usage_page = (uint16_t)usage_page;
                    out[count].usage = (uint16_t)usage;
                }
                depth++;
            } else if (tag == 8 || tag == 9) { /* Input / Output */
                if (depth == 1 && count < max_out) {
                    uint32_t bits = report_size * report_count;
                    if (tag == 8) {
                        out[count].input_bits += bits;
                    } else {
                        out[count].output_bits += bits;
                    }
                }
            } else if (tag == 12) { /* End Collection */
                if (depth <= 0) {
                    return -1;
                }
                depth--;
                if (depth == 0) {
                    count++;
                    if (consumed != NULL) {
                        *consumed = i;
                    }
                    if (stop_after_first) {
                        return count;
                    }
                }
            }
        }
    }

    return depth == 0 ? count : -1;
}

static void test_single_unified_ble_report_map(void)
{
    CHECK(HID_REPORT_DESC_MAX_NUM == 1);
    CHECK(BLE_HID_REPORT_MAP_INDEX == 0);

    const uint8_t *descriptor_start = &desc_hid_report[0];
    const uint8_t *boot_descriptor_start = &desc_boot_report[0];
    CHECK(descriptor_start != boot_descriptor_start);

    const uint8_t *starts[HID_REPORT_DESC_MAX_NUM] = { NULL };
    size_t lens[HID_REPORT_DESC_MAX_NUM] = { 0 };

    CHECK(get_hid_report_desc(NULL, lens, HID_REPORT_DESC_MAX_NUM) == 0);
    CHECK(get_hid_report_desc(starts, NULL, HID_REPORT_DESC_MAX_NUM) == 0);
    CHECK(get_hid_report_desc(starts, lens, 0) == 0);
    CHECK(get_hid_report_desc(starts, lens, HID_REPORT_DESC_MAX_NUM) == 1);
    CHECK(starts[0] == descriptor_start);
    CHECK(lens[0] > 0 && lens[0] <= 512U); /* HIDD_LE_REPORT_MAP_MAX_LEN */

    top_collection_t collections[8];
    size_t consumed = 0;
    int count = parse_top_collections(starts[0], lens[0],
                                      collections, (int)(sizeof(collections) / sizeof(collections[0])),
                                      &consumed, false);
    CHECK(consumed == lens[0]);
    CHECK(count == 3);
    if (count != 3) {
        return;
    }

    /* Keyboard report ID 1: 8 modifier bits + 1 reserved byte + 6 keys. */
    CHECK(collections[0].usage_page == 0x01);
    CHECK(collections[0].usage == 0x06);
    CHECK(collections[0].saw_report_id);
    CHECK(collections[0].report_id == REPORT_ID_KEYBOARD);
    CHECK(collections[0].report_id == 1);
    CHECK(collections[0].input_bits == 64);
    CHECK(collections[0].output_bits == 8);

    /* NKRO report ID 5: 8 modifier bits + 120 key bits, LED output byte. */
    CHECK(collections[1].usage_page == 0x01);
    CHECK(collections[1].usage == 0x06);
    CHECK(collections[1].saw_report_id);
    CHECK(collections[1].report_id == REPORT_ID_NKRO);
    CHECK(collections[1].report_id == 5);
    CHECK(collections[1].input_bits == 128);
    CHECK(collections[1].output_bits == 8);

    /* Mouse report ID 2: 5 buttons + pad + X/Y/wheel + horizontal pan. */
    CHECK(collections[2].usage_page == 0x01);
    CHECK(collections[2].usage == 0x02);
    CHECK(collections[2].saw_report_id);
    CHECK(collections[2].report_id == REPORT_ID_MOUSE);
    CHECK(collections[2].report_id == 2);
    CHECK(collections[2].input_bits == 40);
    CHECK(collections[2].output_bits == 0);
}

static void test_usb_report_descriptors_unchanged(void)
{
    CHECK(ITF_NUM_BOOT_KB == 0);
    CHECK(ITF_NUM_COMPOSITE == 1);
    CHECK(ITF_NUM_FIDO == 2);
    CHECK(ITF_NUM_TOTAL == 3);
    CHECK(tud_hid_descriptor_report_cb(ITF_NUM_BOOT_KB) == &desc_boot_report[0]);
    CHECK(tud_hid_descriptor_report_cb(ITF_NUM_COMPOSITE) == &desc_hid_report[0]);

    top_collection_t boot_collections[2];
    size_t boot_consumed = 0;
    int boot_count = parse_top_collections(&desc_boot_report[0], 512U,
                                           boot_collections,
                                           (int)(sizeof(boot_collections) / sizeof(boot_collections[0])),
                                           &boot_consumed, true);
    CHECK(boot_consumed > 0 && boot_consumed < 128U);
    CHECK(boot_count == 1);
    if (boot_count == 1) {
        CHECK(boot_collections[0].usage_page == 0x01);
        CHECK(boot_collections[0].usage == 0x06);
        CHECK(!boot_collections[0].saw_report_id);
        CHECK(boot_collections[0].report_id == 0);
        CHECK(boot_collections[0].input_bits == 64);
        CHECK(boot_collections[0].output_bits == 8);
    }

    /* The composite USB interface still carries all three report IDs. */
    const uint8_t *starts[1] = { NULL };
    size_t lens[1] = { 0 };
    CHECK(get_hid_report_desc(starts, lens, 1) == 1);
    top_collection_t composite[8];
    size_t composite_consumed = 0;
    int composite_count = parse_top_collections(starts[0], lens[0],
                                                composite,
                                                (int)(sizeof(composite) / sizeof(composite[0])),
                                                &composite_consumed, false);
    CHECK(composite_consumed == lens[0]);
    CHECK(composite_count == 3);
    if (composite_count == 3) {
        CHECK(composite[0].report_id == REPORT_ID_KEYBOARD);
        CHECK(composite[1].report_id == REPORT_ID_NKRO);
        CHECK(composite[2].report_id == REPORT_ID_MOUSE);
    }
}

static uint32_t fnv1a_32(const uint8_t *data, size_t len)
{
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < len; i++) {
        hash ^= data[i];
        hash *= 16777619u;
    }
    return hash;
}

static void test_fido_hid_descriptor(void)
{
    CHECK(FIDO_EPSIZE == 64);
    CHECK(TUD_CONFIG_DESC_LEN == 9);
    CHECK(TUD_HID_DESC_LEN == 25);
    CHECK(TUD_HID_INOUT_DESC_LEN == 32);
    CHECK(TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP == 0x20);

    /* Boot/composite report descriptors and keyboard interfaces stay
     * byte-identical to the pre-FIDO baseline. */
    CHECK(sizeof(desc_boot_report) == 65);
    CHECK(sizeof(desc_hid_report) == 189);
    CHECK(fnv1a_32(desc_boot_report, sizeof(desc_boot_report)) == 0xbc445120u);
    CHECK(fnv1a_32(desc_hid_report, sizeof(desc_hid_report)) == 0x1edd5c23u);

    CHECK(sizeof(desc_fido_report) == 34);
    const uint8_t expected_fido[34] = {
        0x06, 0xD0, 0xF1, 0x09, 0x01, 0xA1, 0x01, 0x09, 0x20,
        0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95, 0x40,
        0x81, 0x02, 0x09, 0x21, 0x15, 0x00, 0x26, 0xFF, 0x00,
        0x75, 0x08, 0x95, 0x40, 0x91, 0x02, 0xC0
    };
    CHECK(memcmp(desc_fido_report, expected_fido, sizeof(expected_fido)) == 0);

    top_collection_t fido[2];
    size_t fido_consumed = 0;
    int fido_count = parse_top_collections(desc_fido_report, sizeof(desc_fido_report),
                                           fido,
                                           (int)(sizeof(fido) / sizeof(fido[0])),
                                           &fido_consumed, false);
    CHECK(fido_count == 1);
    CHECK(fido_consumed == sizeof(desc_fido_report));
    if (fido_count == 1) {
        CHECK(fido[0].usage_page == 0xF1D0);
        CHECK(fido[0].usage == 0x01);
        CHECK(!fido[0].saw_report_id);
        CHECK(fido[0].report_id == 0);
        CHECK(fido[0].input_bits == 512);
        CHECK(fido[0].output_bits == 512);
    }

    CHECK(tud_hid_descriptor_report_cb(ITF_NUM_BOOT_KB) == &desc_boot_report[0]);
    CHECK(tud_hid_descriptor_report_cb(ITF_NUM_COMPOSITE) == &desc_hid_report[0]);
    CHECK(tud_hid_descriptor_report_cb(ITF_NUM_FIDO) == &desc_fido_report[0]);
    CHECK(tud_hid_descriptor_report_cb(3) != &desc_fido_report[0]);
    CHECK(tud_hid_descriptor_report_cb(99) != &desc_fido_report[0]);

    s_config_desc = NULL;
    enable_usb_hid();
    CHECK(s_config_desc != NULL);
    if (s_config_desc != NULL) {
        const uint8_t *d = s_config_desc;
        CHECK(d[0] == 9);
        CHECK(d[1] == TUSB_DESC_CONFIGURATION);
        CHECK(d[2] == 91);
        CHECK(d[3] == 0);
        CHECK(d[4] == 3);      /* bNumInterfaces */
        CHECK(d[5] == 1);
        CHECK(d[6] == 0);
        CHECK(d[7] == 0xA0);   /* remote wakeup */
        CHECK(d[8] == 250);    /* 500 mA */

        /* Interface 0: boot keyboard, byte-unchanged baseline layout. */
        CHECK(d[9] == 9 && d[10] == TUSB_DESC_INTERFACE);
        CHECK(d[11] == ITF_NUM_BOOT_KB && d[12] == 0 && d[13] == 1);
        CHECK(d[14] == TUSB_CLASS_HID && d[15] == 1 && d[16] == 1);
        CHECK(d[18] == 9 && d[19] == HID_DESC_TYPE_HID);
        CHECK(d[23] == 1 && d[24] == HID_DESC_TYPE_REPORT);
        CHECK(d[25] == 65 && d[26] == 0);
        CHECK(d[27] == 7 && d[28] == TUSB_DESC_ENDPOINT);
        CHECK(d[29] == 0x83 && d[30] == TUSB_XFER_INTERRUPT);
        CHECK(d[31] == 16 && d[32] == 0 && d[33] == 10);

        /* Interface 1: composite keyboard/NKRO/mouse. */
        CHECK(d[34] == 9 && d[35] == TUSB_DESC_INTERFACE);
        CHECK(d[36] == ITF_NUM_COMPOSITE && d[37] == 0 && d[38] == 1);
        CHECK(d[39] == TUSB_CLASS_HID && d[40] == 0 && d[41] == 0);
        CHECK(d[43] == 9 && d[44] == HID_DESC_TYPE_HID);
        CHECK(d[48] == 1 && d[49] == HID_DESC_TYPE_REPORT);
        CHECK(d[50] == 189 && d[51] == 0);
        CHECK(d[52] == 7 && d[53] == TUSB_DESC_ENDPOINT);
        CHECK(d[54] == 0x84 && d[55] == TUSB_XFER_INTERRUPT);
        CHECK(d[56] == 16 && d[57] == 0 && d[58] == 10);

        /* Interface 2: FIDO/U2F HID, 64-byte OUT 0x01 then IN 0x81. */
        CHECK(d[59] == 9 && d[60] == TUSB_DESC_INTERFACE);
        CHECK(d[61] == ITF_NUM_FIDO && d[62] == 0 && d[63] == 2);
        CHECK(d[64] == TUSB_CLASS_HID && d[65] == 0 && d[66] == 0);
        CHECK(d[68] == 9 && d[69] == HID_DESC_TYPE_HID);
        CHECK(d[70] == 0x11 && d[71] == 0x01);
        CHECK(d[73] == 1 && d[74] == HID_DESC_TYPE_REPORT);
        CHECK(d[75] == 34 && d[76] == 0);
        CHECK(d[77] == 7 && d[78] == TUSB_DESC_ENDPOINT);
        CHECK(d[79] == 0x01 && d[80] == TUSB_XFER_INTERRUPT);
        CHECK(d[81] == 64 && d[82] == 0 && d[83] == 1);
        CHECK(d[84] == 7 && d[85] == TUSB_DESC_ENDPOINT);
        CHECK(d[86] == 0x81 && d[87] == TUSB_XFER_INTERRUPT);
        CHECK(d[88] == 64 && d[89] == 0 && d[90] == 1);
    }
}

static void test_fido_callback_routing_and_protocol(void)
{
    uint8_t report[64];
    memset(report, 0, sizeof(report));
    report[0] = (uint8_t)KEYBOARD_LED_CAPSLOCK;

    /* FIDO OUT reports go to CTAPHID and never toggle keyboard LEDs. */
    set_caps_state(false);
    s_fido_rx_calls = 0;
    s_fido_rx_len = 0;
    memset(s_fido_rx_buf, 0, sizeof(s_fido_rx_buf));
    tud_hid_set_report_cb(ITF_NUM_FIDO, 0, HID_REPORT_TYPE_OUTPUT, report, 64);
    CHECK(s_fido_rx_calls == 1);
    CHECK(s_fido_rx_len == 64);
    CHECK(memcmp(s_fido_rx_buf, report, 64) == 0);
    CHECK(!is_caps_on());

    /* FIDO RO feature/input reports are not routed as CTAPHID OUT packets. */
    tud_hid_set_report_cb(ITF_NUM_FIDO, 0, HID_REPORT_TYPE_FEATURE, report, 64);
    CHECK(s_fido_rx_calls == 1);

    /* Keyboard LED handling still works for interfaces 0 and 1. */
    tud_hid_set_report_cb(ITF_NUM_BOOT_KB, 0, HID_REPORT_TYPE_OUTPUT, report, 1);
    CHECK(is_caps_on());
    uint8_t caps_off = 0;
    tud_hid_set_report_cb(ITF_NUM_COMPOSITE, REPORT_ID_KEYBOARD,
                          HID_REPORT_TYPE_OUTPUT, &caps_off, 1);
    CHECK(!is_caps_on());
    tud_hid_set_report_cb(ITF_NUM_FIDO, 0, HID_REPORT_TYPE_OUTPUT, report, 0);
    CHECK(s_fido_rx_calls == 2);
    CHECK(!is_caps_on());

    /* Only keyboard interfaces may change the keyboard protocol mode. */
    set_boot_protocol(false);
    CHECK(!is_boot_protocol());
    tud_hid_set_protocol_cb(ITF_NUM_FIDO, 0);
    CHECK(!is_boot_protocol());
    tud_hid_set_protocol_cb(ITF_NUM_BOOT_KB, 0);
    CHECK(is_boot_protocol());
    tud_hid_set_protocol_cb(ITF_NUM_FIDO, 1);
    CHECK(is_boot_protocol());
    tud_hid_set_protocol_cb(ITF_NUM_COMPOSITE, 1);
    CHECK(!is_boot_protocol());
    set_boot_protocol(false);

    /* TinyUSB completion/resume callbacks route to the FIDO glue. */
    s_fido_tx_complete_calls = 0;
    s_fido_tx_failed_calls = 0;
    s_fido_reset_calls = 0;
    tud_hid_report_complete_cb(ITF_NUM_BOOT_KB, report, 16);
    CHECK(s_fido_tx_complete_calls == 0);
    tud_hid_report_complete_cb(ITF_NUM_FIDO, report, 64);
    CHECK(s_fido_tx_complete_calls == 1);
    tud_hid_report_failed_cb(ITF_NUM_FIDO, HID_REPORT_TYPE_INPUT, report, 64);
    CHECK(s_fido_tx_failed_calls == 1);
    /* FIDO OUT/feature failures must not clear the IN-flight state. */
    tud_hid_report_failed_cb(ITF_NUM_FIDO, HID_REPORT_TYPE_OUTPUT, report, 64);
    CHECK(s_fido_tx_failed_calls == 1);
    tud_hid_report_failed_cb(ITF_NUM_FIDO, HID_REPORT_TYPE_FEATURE, report, 64);
    CHECK(s_fido_tx_failed_calls == 1);
    tud_hid_report_failed_cb(ITF_NUM_COMPOSITE, HID_REPORT_TYPE_INPUT, report, 16);
    CHECK(s_fido_tx_failed_calls == 1);
    tud_mount_cb();
    tud_umount_cb();
    tud_suspend_cb(true);
    tud_resume_cb();
    CHECK(s_fido_reset_calls == 4);
}

static void test_protocol_and_nkro_flags(void)
{
    set_boot_protocol(false);
    CHECK(!is_boot_protocol());
    set_boot_protocol(true);
    CHECK(is_boot_protocol());
    set_boot_protocol(false);

    set_nkro_flag(true);
    CHECK(get_nkro_flag());
    set_nkro_flag(false);
    CHECK(!get_nkro_flag());
}

int main(void)
{
    test_single_unified_ble_report_map();
    test_usb_report_descriptors_unchanged();
    test_fido_hid_descriptor();
    test_fido_callback_routing_and_protocol();
    test_protocol_and_nkro_flags();

    if (failures) {
        fprintf(stderr, "BLE report map tests failed: %d\n", failures);
        return 1;
    }
    printf("PASS BLE HID single composite report map and USB descriptor tests\n");
    return 0;
}
