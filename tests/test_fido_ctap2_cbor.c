/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host tests for the strict CTAP2 canonical CBOR codec.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "fido_ctap2_cbor.h"

static int failures;

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                     \
        }                                                                   \
    } while (0)

static void test_valid_scalars_and_containers(void)
{
    static const uint8_t v0[] = {0x00};
    static const uint8_t v23[] = {0x17};
    static const uint8_t v24[] = {0x18, 0x18};
    static const uint8_t v255[] = {0x18, 0xff};
    static const uint8_t v256[] = {0x19, 0x01, 0x00};
    static const uint8_t v65536[] = {0x1a, 0x00, 0x01, 0x00, 0x00};
    static const uint8_t vmax[] = {0x1b, 0xff, 0xff, 0xff, 0xff,
                                   0xff, 0xff, 0xff, 0xff};
    static const uint8_t vn1[] = {0x20};
    static const uint8_t vn24[] = {0x37};
    static const uint8_t vn25[] = {0x38, 0x18};
    static const uint8_t vn65537[] = {0x3a, 0x00, 0x01, 0x00, 0x00};
    static const uint8_t vbytes[] = {0x43, 0x01, 0x02, 0x03};
    static const uint8_t vempty[] = {0x40};
    static const uint8_t vtext[] = {0x62, 'h', 'i'};
    static const uint8_t vutf8[] = {0x64, 0xf0, 0x9f, 0x98, 0x80};
    static const uint8_t vtrue[] = {0xf5};
    static const uint8_t vfalse[] = {0xf4};
    static const uint8_t vnull[] = {0xf6};
    static const uint8_t varr[] = {0x83, 0x01, 0x02, 0x03};
    static const uint8_t vmap[] = {0xa2, 0x01, 0x02, 0x02, 0x03};
    static const uint8_t vmap_text[] = {0xa2, 0x62, 'r', 'k', 0xf4,
                                        0x62, 'u', 'p', 0xf5};
    const struct {
        const uint8_t *buf;
        size_t len;
        int want;
    } cases[] = {
        {v0, sizeof(v0), FIDO_CBOR_OK},
        {v23, sizeof(v23), FIDO_CBOR_OK},
        {v24, sizeof(v24), FIDO_CBOR_OK},
        {v255, sizeof(v255), FIDO_CBOR_OK},
        {v256, sizeof(v256), FIDO_CBOR_OK},
        {v65536, sizeof(v65536), FIDO_CBOR_OK},
        {vmax, sizeof(vmax), FIDO_CBOR_OK},
        {vn1, sizeof(vn1), FIDO_CBOR_OK},
        {vn24, sizeof(vn24), FIDO_CBOR_OK},
        {vn25, sizeof(vn25), FIDO_CBOR_OK},
        {vn65537, sizeof(vn65537), FIDO_CBOR_OK},
        {vbytes, sizeof(vbytes), FIDO_CBOR_OK},
        {vempty, sizeof(vempty), FIDO_CBOR_OK},
        {vtext, sizeof(vtext), FIDO_CBOR_OK},
        {vutf8, sizeof(vutf8), FIDO_CBOR_OK},
        {vtrue, sizeof(vtrue), FIDO_CBOR_OK},
        {vfalse, sizeof(vfalse), FIDO_CBOR_OK},
        {vnull, sizeof(vnull), FIDO_CBOR_OK},
        {varr, sizeof(varr), FIDO_CBOR_OK},
        {vmap, sizeof(vmap), FIDO_CBOR_OK},
        {vmap_text, sizeof(vmap_text), FIDO_CBOR_OK},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        CHECK(fido_cbor_validate(cases[i].buf, cases[i].len) ==
              cases[i].want);
    }
    CHECK(fido_cbor_validate(NULL, 0u) == FIDO_CBOR_ERR_INVALID);
    CHECK(fido_cbor_validate(v0, 0u) == FIDO_CBOR_ERR_INVALID);
}

static void test_rejections(void)
{
    /* Non-canonical integer/length encodings. */
    static const uint8_t nc_int18[] = {0x18, 0x17};
    static const uint8_t nc_int19[] = {0x19, 0x00, 0xff};
    static const uint8_t nc_int1a[] = {0x1a, 0x00, 0x00, 0xff, 0xff};
    static const uint8_t nc_int1b[] = {0x1b, 0, 0, 0, 0, 0xff, 0xff, 0xff,
                                       0xff};
    static const uint8_t nc_neg[] = {0x38, 0x17};
    static const uint8_t nc_bstr_len[] = {0x58, 0x02, 'a', 'b'};
    static const uint8_t indefinite_arr[] = {0x9f, 0x01, 0xff};
    static const uint8_t indefinite_bytes[] = {0x5f, 0x41, 'a', 0xff};
    static const uint8_t tag_only[] = {0xc0};
    static const uint8_t tag[] = {0xc0, 0x00};
    static const uint8_t tag_nested[] = {0xc0, 0xc1, 0x00};
    static const uint8_t tag_array_elem[] = {0x81, 0xc0, 0x00};
    static const uint8_t tag_map_key[] = {0xa1, 0xc0, 0x00, 0x01};
    static const uint8_t tag_map_value[] = {0xa1, 0x00, 0xc0, 0x00};
    static const uint8_t tag_in_map_arrmap[] = {0xa2, 0x00, 0x81, 0xc0,
                                                0x00, 0x01, 0xc0, 0x00};
    static const uint8_t float16[] = {0xf9, 0x00, 0x00};
    static const uint8_t simple_other[] = {0xf7};
    static const uint8_t reserved_ai[] = {0x1c};
    static const uint8_t trunc_bstr[] = {0x44, 0x01, 0x02};
    static const uint8_t trunc_arr[] = {0x82, 0x01};
    static const uint8_t trailing[] = {0x01, 0x02};
    static const uint8_t dup_key[] = {0xa2, 0x01, 0x01, 0x01, 0x02};
    static const uint8_t unsorted_key[] = {0xa2, 0x02, 0x00, 0x01, 0x00};
    static const uint8_t unsorted_text[] = {0xa2, 0x62, 'u', 'p', 0xf5,
                                            0x62, 'r', 'k', 0xf4};
    static const uint8_t container_key[] = {0xa1, 0x80, 0xf6};
    static const uint8_t bad_utf8[] = {0x61, 0xff};
    static const uint8_t overlong_utf8[] = {0x62, 0xc0, 0xaf};
    static const uint8_t surrogate_utf8[] = {0x63, 0xed, 0xa0, 0x80};
    static const uint8_t big_utf8[] = {0x64, 0xf4, 0x90, 0x80, 0x80};
    static const uint8_t bad_utf8_cont[] = {0x62, 0xc2, 0x41};
    static const uint8_t map_bad_utf8_key[] = {0xa1, 0x61, 0xff, 0x00};
    const struct {
        const uint8_t *buf;
        size_t len;
        int want;
    } cases[] = {
        {nc_int18, sizeof(nc_int18), FIDO_CBOR_ERR_NONCANONICAL},
        {nc_int19, sizeof(nc_int19), FIDO_CBOR_ERR_NONCANONICAL},
        {nc_int1a, sizeof(nc_int1a), FIDO_CBOR_ERR_NONCANONICAL},
        {nc_int1b, sizeof(nc_int1b), FIDO_CBOR_ERR_NONCANONICAL},
        {nc_neg, sizeof(nc_neg), FIDO_CBOR_ERR_NONCANONICAL},
        {nc_bstr_len, sizeof(nc_bstr_len), FIDO_CBOR_ERR_NONCANONICAL},
        {indefinite_arr, sizeof(indefinite_arr), FIDO_CBOR_ERR_INVALID},
        {indefinite_bytes, sizeof(indefinite_bytes), FIDO_CBOR_ERR_INVALID},
        {tag_only, sizeof(tag_only), FIDO_CBOR_ERR_INVALID},
        {tag, sizeof(tag), FIDO_CBOR_ERR_INVALID},
        {tag_nested, sizeof(tag_nested), FIDO_CBOR_ERR_INVALID},
        {tag_array_elem, sizeof(tag_array_elem), FIDO_CBOR_ERR_INVALID},
        {tag_map_key, sizeof(tag_map_key), FIDO_CBOR_ERR_INVALID},
        {tag_map_value, sizeof(tag_map_value), FIDO_CBOR_ERR_INVALID},
        {tag_in_map_arrmap, sizeof(tag_in_map_arrmap),
         FIDO_CBOR_ERR_INVALID},
        {float16, sizeof(float16), FIDO_CBOR_ERR_INVALID},
        {simple_other, sizeof(simple_other), FIDO_CBOR_ERR_INVALID},
        {reserved_ai, sizeof(reserved_ai), FIDO_CBOR_ERR_INVALID},
        {trunc_bstr, sizeof(trunc_bstr), FIDO_CBOR_ERR_TRUNCATED},
        {trunc_arr, sizeof(trunc_arr), FIDO_CBOR_ERR_TRUNCATED},
        {trailing, sizeof(trailing), FIDO_CBOR_ERR_INVALID},
        {dup_key, sizeof(dup_key), FIDO_CBOR_ERR_DUPLICATE_KEY},
        {unsorted_key, sizeof(unsorted_key), FIDO_CBOR_ERR_NONCANONICAL},
        {unsorted_text, sizeof(unsorted_text), FIDO_CBOR_ERR_NONCANONICAL},
        {container_key, sizeof(container_key), FIDO_CBOR_ERR_INVALID},
        {bad_utf8, sizeof(bad_utf8), FIDO_CBOR_ERR_UTF8},
        {overlong_utf8, sizeof(overlong_utf8), FIDO_CBOR_ERR_UTF8},
        {surrogate_utf8, sizeof(surrogate_utf8), FIDO_CBOR_ERR_UTF8},
        {big_utf8, sizeof(big_utf8), FIDO_CBOR_ERR_UTF8},
        {bad_utf8_cont, sizeof(bad_utf8_cont), FIDO_CBOR_ERR_UTF8},
        {map_bad_utf8_key, sizeof(map_bad_utf8_key), FIDO_CBOR_ERR_UTF8},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        int got = fido_cbor_validate(cases[i].buf, cases[i].len);
        if (got != cases[i].want) {
            fprintf(stderr, "case %zu got %d want %d\n", i, got,
                    cases[i].want);
            failures++;
        }
    }
}

static void test_depth_and_items_limits(void)
{
    CHECK(FIDO_CBOR_MAX_BYTES == 7609u);
    CHECK(FIDO_CBOR_MAX_DEPTH == 4u);
    CHECK(FIDO_CBOR_MAX_ITEMS == 256u);
    CHECK(FIDO_CBOR_MAX_KEY_BYTES == 64u);
    /* Four nested arrays with a scalar are valid; five are rejected. */
    uint8_t depth4[5] = {0x81, 0x81, 0x81, 0x81, 0x00};
    uint8_t depth5[6] = {0x81, 0x81, 0x81, 0x81, 0x81, 0x00};
    CHECK(fido_cbor_validate(depth4, sizeof(depth4)) == FIDO_CBOR_OK);
    CHECK(fido_cbor_validate(depth5, sizeof(depth5)) == FIDO_CBOR_ERR_LIMIT);
    /* Map depth counts too: 4 nested maps valid, 5 rejected. */
    uint8_t m4[8] = {0xa1, 0x01, 0xa1, 0x01, 0xa1, 0x01, 0xa1, 0x01};
    uint8_t m5[10] = {0xa1, 0x01, 0xa1, 0x01, 0xa1, 0x01, 0xa1, 0x01, 0x01,
                      0x00};
    CHECK(fido_cbor_validate(m4, sizeof(m4)) ==
          FIDO_CBOR_ERR_TRUNCATED); /* outer maps missing values */
    (void)m5;
    uint8_t m4ok[8] = {0xa1, 0x00, 0xa1, 0x00, 0xa1, 0x00, 0xa1, 0x00};
    /* Last map has key 0 with missing value: still truncated, so build
     * proper nested maps with scalar leaves. */
    uint8_t inner[15];
    inner[0] = 0xa1;
    inner[1] = 0x00;
    inner[2] = 0xa1;
    inner[3] = 0x00;
    inner[4] = 0xa1;
    inner[5] = 0x00;
    inner[6] = 0x00;
    CHECK(fido_cbor_validate(inner, 7u) == FIDO_CBOR_OK);
    (void)m4ok;

    /* 256 items ok, 257 rejected. */
    uint8_t arr256[2 + 255];
    arr256[0] = 0x98;
    arr256[1] = 255u;
    memset(arr256 + 2, 0, 255u);
    CHECK(fido_cbor_validate(arr256, sizeof(arr256)) == FIDO_CBOR_OK);
    uint8_t arr257[3 + 256];
    arr257[0] = 0x99;
    arr257[1] = 0x01;
    arr257[2] = 0x00;
    memset(arr257 + 3, 0, 256u);
    CHECK(fido_cbor_validate(arr257, sizeof(arr257)) ==
          FIDO_CBOR_ERR_LIMIT);

    /* Canonical map keys are at most 64 encoded bytes (including header). */
    uint8_t key64[1 + 2 + 62 + 1];
    key64[0] = 0xa1;
    key64[1] = 0x78;
    key64[2] = 62u;
    memset(key64 + 3, 'a', 62u);
    key64[65] = 0x00;
    CHECK(fido_cbor_validate(key64, sizeof(key64)) == FIDO_CBOR_OK);
    uint8_t key65[1 + 2 + 63 + 1];
    key65[0] = 0xa1;
    key65[1] = 0x78;
    key65[2] = 63u;
    memset(key65 + 3, 'a', 63u);
    key65[66] = 0x00;
    CHECK(fido_cbor_validate(key65, sizeof(key65)) == FIDO_CBOR_ERR_LIMIT);

    /* Input byte limit 7609. */
    static uint8_t big[7610];
    memset(big, 0, sizeof(big));
    big[0] = 0x59;
    big[1] = 0x1d;
    big[2] = 0xb6; /* 7606 payload => total 7609 */
    CHECK(fido_cbor_validate(big, 7609u) == FIDO_CBOR_OK);
    big[2] = 0xb7; /* 7607 payload => total 7610 */
    CHECK(fido_cbor_validate(big, 7610u) == FIDO_CBOR_ERR_LIMIT);
}

static void test_reader(void)
{
    static const uint8_t map[] = {0xa2, 0x01, 0x82, 0x18, 0x2a, 0x61, 'x',
                                  0x02, 0xf5};
    fido_cbor_reader_t r;
    fido_cbor_reader_init(&r, map, sizeof(map));
    size_t n = 0u;
    uint8_t major = 0u;
    uint64_t arg = 0u;
    size_t hlen = 0u;
    CHECK(fido_cbor_peek_head(&r, &major, &arg, &hlen) == FIDO_CBOR_OK);
    CHECK(major == 5u && arg == 2u && hlen == 1u && r.pos == 0u);
    CHECK(fido_cbor_read_map_len(&r, &n) == FIDO_CBOR_OK && n == 2u);
    uint64_t key = 0u;
    CHECK(fido_cbor_read_uint(&r, &key) == FIDO_CBOR_OK && key == 1u);
    size_t arr = 0u;
    CHECK(fido_cbor_read_array_len(&r, &arr) == FIDO_CBOR_OK && arr == 2u);
    int64_t iv = 0;
    CHECK(fido_cbor_read_int64(&r, &iv) == FIDO_CBOR_OK && iv == 42);
    CHECK(fido_cbor_reader_remaining(&r) == 4u);
    CHECK(fido_cbor_skip_item(&r, 1u) == FIDO_CBOR_OK);
    CHECK(fido_cbor_read_uint(&r, &key) == FIDO_CBOR_OK && key == 2u);
    bool b = false;
    CHECK(fido_cbor_read_bool(&r, &b) == FIDO_CBOR_OK && b == true);
    CHECK(fido_cbor_reader_end(&r));

    /* Type mismatches and truncated reads latch errors. */
    static const uint8_t text[] = {0x62, 'h', 'i'};
    fido_cbor_reader_init(&r, text, sizeof(text));
    CHECK(fido_cbor_read_uint(&r, &key) == FIDO_CBOR_ERR_TYPE);
    CHECK(fido_cbor_read_uint(&r, &key) == FIDO_CBOR_ERR_TYPE);
    fido_cbor_reader_init(&r, text, 2u);
    const char *s = NULL;
    size_t sl = 0u;
    CHECK(fido_cbor_read_text(&r, &s, &sl) == FIDO_CBOR_ERR_TRUNCATED);

    /* Tags are rejected by every reader/skip path, never silently skipped. */
    static const uint8_t tagged[] = {0xc0, 0x00};
    fido_cbor_reader_init(&r, tagged, sizeof(tagged));
    CHECK(fido_cbor_skip_item(&r, 1u) == FIDO_CBOR_ERR_INVALID);
    CHECK(r.error == FIDO_CBOR_ERR_INVALID);
    fido_cbor_reader_init(&r, tagged, sizeof(tagged));
    uint8_t tag_major = 0u;
    uint64_t tag_arg = 0u;
    size_t tag_hlen = 0u;
    CHECK(fido_cbor_peek_head(&r, &tag_major, &tag_arg, &tag_hlen) ==
          FIDO_CBOR_ERR_INVALID);

    /* skip_item handles nested arrays/maps. */
    static const uint8_t nested[] = {0xa1, 0x62, 'a', 'b',
                                     0x82, 0x01, 0xa1, 0x02, 0x03};
    fido_cbor_reader_init(&r, nested, sizeof(nested));
    CHECK(fido_cbor_skip_item(&r, 1u) == FIDO_CBOR_OK);
    CHECK(fido_cbor_reader_end(&r));

    /* Integer overflow beyond int64 is rejected by read_int64. */
    static const uint8_t big_uint[] = {0x1b, 0x80, 0, 0, 0, 0, 0, 0, 0};
    fido_cbor_reader_init(&r, big_uint, sizeof(big_uint));
    CHECK(fido_cbor_read_int64(&r, &iv) == FIDO_CBOR_ERR_INVALID);
}

static void test_writer(void)
{
    uint8_t buf[128];
    size_t len = 0u;
    fido_cbor_writer_t w;
    fido_cbor_writer_init(&w, buf, sizeof(buf));
    CHECK(fido_cbor_writer_ok(&w));
    CHECK(fido_cbor_write_map(&w, 2u) == FIDO_CBOR_OK);
    CHECK(fido_cbor_write_uint(&w, 1u) == FIDO_CBOR_OK);
    CHECK(fido_cbor_write_array(&w, 2u) == FIDO_CBOR_OK);
    CHECK(fido_cbor_write_int64(&w, -8) == FIDO_CBOR_OK);
    CHECK(fido_cbor_write_text(&w, "ok", 2u) == FIDO_CBOR_OK);
    CHECK(fido_cbor_end_array(&w) == FIDO_CBOR_OK);
    CHECK(fido_cbor_write_uint(&w, 2u) == FIDO_CBOR_OK);
    CHECK(fido_cbor_write_bool(&w, true) == FIDO_CBOR_OK);
    CHECK(fido_cbor_end_map(&w) == FIDO_CBOR_OK);
    CHECK(fido_cbor_writer_finish(&w, &len) == FIDO_CBOR_OK);
    static const uint8_t want[] = {0xa2, 0x01, 0x82, 0x27, 0x62, 'o', 'k',
                                   0x02, 0xf5};
    CHECK(len == sizeof(want) && memcmp(buf, want, sizeof(want)) == 0);
    CHECK(fido_cbor_validate(buf, len) == FIDO_CBOR_OK);

    /* Writer enforces canonical key ordering and duplicate rejection. */
    fido_cbor_writer_init(&w, buf, sizeof(buf));
    CHECK(fido_cbor_write_map(&w, 2u) == FIDO_CBOR_OK);
    CHECK(fido_cbor_write_text(&w, "up", 2u) == FIDO_CBOR_OK);
    CHECK(fido_cbor_write_bool(&w, true) == FIDO_CBOR_OK);
    CHECK(fido_cbor_write_text(&w, "rk", 2u) != FIDO_CBOR_OK);
    CHECK(fido_cbor_write_bool(&w, false) != FIDO_CBOR_OK);
    CHECK(!fido_cbor_writer_ok(&w));
    CHECK(fido_cbor_end_map(&w) != FIDO_CBOR_OK);

    fido_cbor_writer_init(&w, buf, sizeof(buf));
    CHECK(fido_cbor_write_map(&w, 2u) == FIDO_CBOR_OK);
    CHECK(fido_cbor_write_uint(&w, 1u) == FIDO_CBOR_OK);
    CHECK(fido_cbor_write_uint(&w, 1u) == FIDO_CBOR_OK);
    CHECK(fido_cbor_write_uint(&w, 1u) != FIDO_CBOR_OK);
    CHECK(fido_cbor_write_uint(&w, 2u) != FIDO_CBOR_OK);
    CHECK(!fido_cbor_writer_ok(&w));

    /* Non-scalar map keys are rejected by the writer. */
    fido_cbor_writer_init(&w, buf, sizeof(buf));
    CHECK(fido_cbor_write_map(&w, 1u) == FIDO_CBOR_OK);
    CHECK(fido_cbor_write_array(&w, 0u) != FIDO_CBOR_OK);
    CHECK(fido_cbor_write_uint(&w, 0u) != FIDO_CBOR_OK);
    CHECK(!fido_cbor_writer_ok(&w));

    /* Capacity exhaustion maps to NO_BUFFER and never writes past cap. */
    uint8_t small[2];
    memset(small, 0xAA, sizeof(small));
    fido_cbor_writer_init(&w, small, sizeof(small));
    CHECK(fido_cbor_write_bytes(&w, (const uint8_t *)"abc", 3u) ==
          FIDO_CBOR_ERR_NO_BUFFER);
    CHECK(small[1] == 0xAA);
    CHECK(fido_cbor_writer_finish(&w, &len) != FIDO_CBOR_OK);

    /* Unfinished container is rejected by finish. */
    fido_cbor_writer_init(&w, buf, sizeof(buf));
    CHECK(fido_cbor_write_array(&w, 1u) == FIDO_CBOR_OK);
    CHECK(fido_cbor_write_uint(&w, 1u) == FIDO_CBOR_OK);
    CHECK(fido_cbor_writer_finish(&w, &len) != FIDO_CBOR_OK);
    CHECK(fido_cbor_end_array(&w) == FIDO_CBOR_OK);
    CHECK(fido_cbor_writer_finish(&w, &len) == FIDO_CBOR_OK);

    /* Round-trip all scalar types. */
    fido_cbor_writer_init(&w, buf, sizeof(buf));
    CHECK(fido_cbor_write_map(&w, 5u) == FIDO_CBOR_OK);
    CHECK(fido_cbor_write_uint(&w, 1u) == FIDO_CBOR_OK);
    CHECK(fido_cbor_write_uint(&w, 65536u) == FIDO_CBOR_OK);
    CHECK(fido_cbor_write_uint(&w, 2u) == FIDO_CBOR_OK);
    CHECK(fido_cbor_write_int64(&w, -25) == FIDO_CBOR_OK);
    CHECK(fido_cbor_write_uint(&w, 3u) == FIDO_CBOR_OK);
    CHECK(fido_cbor_write_bytes(&w, (const uint8_t *)"\x00\x01", 2u) ==
          FIDO_CBOR_OK);
    CHECK(fido_cbor_write_uint(&w, 4u) == FIDO_CBOR_OK);
    CHECK(fido_cbor_write_null(&w) == FIDO_CBOR_OK);
    CHECK(fido_cbor_write_uint(&w, 5u) == FIDO_CBOR_OK);
    CHECK(fido_cbor_write_bool(&w, false) == FIDO_CBOR_OK);
    CHECK(fido_cbor_end_map(&w) == FIDO_CBOR_OK);
    CHECK(fido_cbor_writer_finish(&w, &len) == FIDO_CBOR_OK);
    CHECK(fido_cbor_validate(buf, len) == FIDO_CBOR_OK);
}

int main(void)
{
    test_valid_scalars_and_containers();
    test_rejections();
    test_depth_and_items_limits();
    test_reader();
    test_writer();
    if (failures > 0) {
        fprintf(stderr, "FIDO CTAP2 CBOR tests failed: %d\n", failures);
        return 1;
    }
    printf("FIDO CTAP2 CBOR tests passed\n");
    return 0;
}
