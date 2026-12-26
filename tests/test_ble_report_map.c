#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "hid_desc.h"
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

int tinyusb_driver_install(const tinyusb_config_t *cfg)
{
    (void)cfg;
    return 0;
}

extern uint8_t const desc_hid_report[];
extern uint8_t const desc_boot_report[];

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
    CHECK(ITF_NUM_TOTAL == 2);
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
    test_protocol_and_nkro_flags();

    if (failures) {
        fprintf(stderr, "BLE report map tests failed: %d\n", failures);
        return 1;
    }
    printf("PASS BLE HID single composite report map and USB descriptor tests\n");
    return 0;
}
