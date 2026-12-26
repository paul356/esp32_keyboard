#include <stdio.h>
#include <stdint.h>

#include "mouse_report.h"
#include "report.h"

static int failures;

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                     \
        }                                                                   \
    } while (0)

static void test_clamp(void)
{
    CHECK(mouse_report_clamp_delta(0) == 0);
    CHECK(mouse_report_clamp_delta(1) == 1);
    CHECK(mouse_report_clamp_delta(-1) == -1);
    CHECK(mouse_report_clamp_delta(127) == 127);
    CHECK(mouse_report_clamp_delta(-127) == -127);
    CHECK(mouse_report_clamp_delta(128) == 127);
    CHECK(mouse_report_clamp_delta(-128) == -127);
    CHECK(mouse_report_clamp_delta(300) == 127);
    CHECK(mouse_report_clamp_delta(-300) == -127);
    CHECK(mouse_report_clamp_delta(INT16_MAX) == 127);
    CHECK(mouse_report_clamp_delta(INT16_MIN) == -127);
}

static void test_pack(void)
{
    uint8_t out[MOUSE_REPORT_LEN] = {0};

    CHECK(MOUSE_REPORT_LEN == 5);

    /* Left click, right click and button 5, upper bits ignored. */
    mouse_report_pack((uint8_t)(0x01 | 0x02 | 0x10 | 0xE0), 1, -1, 0, 0, out);
    CHECK(out[0] == 0x13);
    CHECK(out[1] == 0x01);
    CHECK(out[2] == 0xFF);
    CHECK(out[3] == 0x00);
    CHECK(out[4] == 0x00);

    /* Out-of-range signed deltas clamp to -127..127. */
    mouse_report_pack(0x1F, 300, -300, 128, -128, out);
    CHECK(out[0] == 0x1F);
    CHECK(out[1] == 0x7F);
    CHECK(out[2] == 0x81);
    CHECK(out[3] == 0x7F);
    CHECK(out[4] == 0x81);

    /* Zeroed release packet must clear buttons and all motion fields. */
    mouse_report_pack(0, 0, 0, 0, 0, out);
    for (int i = 0; i < MOUSE_REPORT_LEN; i++) {
        CHECK(out[i] == 0);
    }
}

static void test_report_id(void)
{
    CHECK(REPORT_ID_KEYBOARD == 1);
    CHECK(REPORT_ID_MOUSE == 2);
}

int main(void)
{
    test_report_id();
    test_clamp();
    test_pack();
    if (failures) {
        fprintf(stderr, "mouse report tests failed: %d\n", failures);
        return 1;
    }
    printf("PASS mouse report pack/clamp tests\n");
    return 0;
}
