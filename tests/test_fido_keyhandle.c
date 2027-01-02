/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host tests for the U2F 64-byte key-handle wrap/unwrap crypto.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "fido_common.h"
#include "fido_crypto.h"
#include "fido_keyhandle.h"

static int failures;

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                     \
        }                                                                   \
    } while (0)

typedef struct {
    uint8_t next;
    uint8_t fixed[16];
    size_t fixed_len;
    int calls;
} test_rng_t;

static int test_rng_cb(void *ctx, uint8_t *out, size_t len)
{
    test_rng_t *rng = (test_rng_t *)ctx;
    rng->calls++;
    for (size_t i = 0; i < len; i++) {
        if (rng->fixed_len > 0u) {
            out[i] = rng->fixed[i % rng->fixed_len];
        } else {
            out[i] = (uint8_t)(rng->next++);
        }
    }
    return 0;
}

static const uint8_t APP_HASH[32] = {
    0xe3, 0x06, 0x10, 0xe8, 0xa1, 0x62, 0x11, 0x59,
    0x60, 0xfe, 0x1e, 0xc2, 0x23, 0xe6, 0x52, 0x9c,
    0x9f, 0x4b, 0x6e, 0x80, 0x20, 0x0d, 0xcb, 0x5e,
    0x5c, 0x32, 0x1c, 0x8a, 0xf1, 0xe2, 0xb1, 0xbf,
};

/* Independently computed with Python cryptography AESGCM + hmac:
 * master = 00..1f, app = SHA256("ssh:"), scalar = 01..20,
 * nonce = a0..ab. */
static const uint8_t EXPECTED_HANDLE[64] = {
    0x46, 0x4b, 0x01, 0x01, 0xa0, 0xa1, 0xa2, 0xa3,
    0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xab,
    0xcd, 0x23, 0x75, 0x82, 0x8b, 0x7c, 0x34, 0xa3,
    0x50, 0x19, 0x26, 0x00, 0x85, 0x56, 0x41, 0x2a,
    0xa1, 0x07, 0x96, 0x72, 0x72, 0x5a, 0xf6, 0x5d,
    0x7a, 0xcf, 0xb0, 0xba, 0x11, 0x83, 0xee, 0x22,
    0x8a, 0x1a, 0x4d, 0xd7, 0x9e, 0x74, 0x28, 0x9f,
    0x2b, 0x18, 0x5a, 0x39, 0x94, 0x44, 0xb9, 0xd2,
};

static bool all_zero(const uint8_t *buf, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        if (buf[i] != 0u) {
            return false;
        }
    }
    return true;
}

static void test_fixed_vector_and_roundtrip(void)
{
    uint8_t master[32];
    uint8_t scalar[32];
    for (size_t i = 0; i < 32; i++) {
        master[i] = (uint8_t)i;
        scalar[i] = (uint8_t)(i + 1u);
    }
    uint8_t nonce[12];
    for (size_t i = 0; i < 12; i++) {
        nonce[i] = (uint8_t)(0xa0u + i);
    }
    test_rng_t rng_state = {.fixed_len = 12};
    memcpy(rng_state.fixed, nonce, sizeof(nonce));
    fido_rng_t rng = {.fn = test_rng_cb, .ctx = &rng_state};

    uint8_t handle[FIDO_KEY_HANDLE_SIZE];
    CHECK(fido_keyhandle_wrap(master, APP_HASH, scalar, &rng, handle) ==
          FIDO_OK);
    CHECK(memcmp(handle, EXPECTED_HANDLE, sizeof(handle)) == 0);
    CHECK(handle[2] == FIDO_KEYHANDLE_VERSION);
    CHECK(handle[3] == FIDO_KEYHANDLE_FLAG_UP_REQUIRED);

    uint8_t out[32];
    memset(out, 0xAA, sizeof(out));
    CHECK(fido_keyhandle_unwrap(master, APP_HASH, handle, out) == FIDO_OK);
    CHECK(memcmp(out, scalar, sizeof(scalar)) == 0);

    /* A second wrap with a different nonce yields a different handle but
     * unwraps to the same scalar. */
    test_rng_t rng2_state = {.next = 0x30};
    fido_rng_t rng2 = {.fn = test_rng_cb, .ctx = &rng2_state};
    uint8_t handle2[FIDO_KEY_HANDLE_SIZE];
    CHECK(fido_keyhandle_wrap(master, APP_HASH, scalar, &rng2, handle2) ==
          FIDO_OK);
    CHECK(memcmp(handle, handle2, sizeof(handle)) != 0);
    memset(out, 0xAA, sizeof(out));
    CHECK(fido_keyhandle_unwrap(master, APP_HASH, handle2, out) == FIDO_OK);
    CHECK(memcmp(out, scalar, sizeof(scalar)) == 0);
}

static void test_tamper_every_field(void)
{
    uint8_t master[32];
    uint8_t scalar[32];
    for (size_t i = 0; i < 32; i++) {
        master[i] = (uint8_t)(0x40u + i);
        scalar[i] = (uint8_t)(0x70u + i);
    }
    test_rng_t rng_state = {.next = 0x10};
    fido_rng_t rng = {.fn = test_rng_cb, .ctx = &rng_state};
    uint8_t handle[FIDO_KEY_HANDLE_SIZE];
    CHECK(fido_keyhandle_wrap(master, APP_HASH, scalar, &rng, handle) ==
          FIDO_OK);

    /* Tamper magic, version, flags, nonce, ciphertext and tag. */
    const size_t magic0[] = {0, 1};
    for (size_t i = 0; i < 2; i++) {
        uint8_t bad[64];
        memcpy(bad, handle, sizeof(bad));
        bad[magic0[i]] ^= 0x01u;
        uint8_t out[32];
        memset(out, 0x5A, sizeof(out));
        CHECK(fido_keyhandle_unwrap(master, APP_HASH, bad, out) != FIDO_OK);
        CHECK(all_zero(out, sizeof(out)));
    }
    {
        uint8_t bad[64];
        memcpy(bad, handle, sizeof(bad));
        bad[2] = 2;
        uint8_t out[32];
        memset(out, 0x5A, sizeof(out));
        CHECK(fido_keyhandle_unwrap(master, APP_HASH, bad, out) != FIDO_OK);
        CHECK(all_zero(out, sizeof(out)));
    }
    /* Flags: reserved bits rejected (bit0 required). */
    const uint8_t bad_flags[] = {0x00, 0x02, 0x03, 0x81, 0xFF};
    for (size_t i = 0; i < sizeof(bad_flags); i++) {
        uint8_t bad[64];
        memcpy(bad, handle, sizeof(bad));
        bad[3] = bad_flags[i];
        uint8_t out[32];
        memset(out, 0x5A, sizeof(out));
        CHECK(fido_keyhandle_unwrap(master, APP_HASH, bad, out) != FIDO_OK);
        CHECK(all_zero(out, sizeof(out)));
    }
    /* Nonce tamper -> derived key mismatch / GCM failure. */
    for (size_t off = 4; off < 16; off++) {
        uint8_t bad[64];
        memcpy(bad, handle, sizeof(bad));
        bad[off] ^= 0x80u;
        uint8_t out[32];
        memset(out, 0x5A, sizeof(out));
        CHECK(fido_keyhandle_unwrap(master, APP_HASH, bad, out) != FIDO_OK);
        CHECK(all_zero(out, sizeof(out)));
    }
    /* Ciphertext / tag tamper. */
    for (size_t off = 16; off < 64; off++) {
        uint8_t bad[64];
        memcpy(bad, handle, sizeof(bad));
        bad[off] ^= 0x01u;
        uint8_t out[32];
        memset(out, 0x5A, sizeof(out));
        CHECK(fido_keyhandle_unwrap(master, APP_HASH, bad, out) != FIDO_OK);
        CHECK(all_zero(out, sizeof(out)));
    }

    /* Wrong appIdHash (single bit) and wrong master key. */
    uint8_t wrong_app[32];
    memcpy(wrong_app, APP_HASH, sizeof(wrong_app));
    wrong_app[31] ^= 0x01u;
    uint8_t out[32];
    memset(out, 0x5A, sizeof(out));
    CHECK(fido_keyhandle_unwrap(master, wrong_app, handle, out) != FIDO_OK);
    CHECK(all_zero(out, sizeof(out)));

    uint8_t wrong_master[32];
    memcpy(wrong_master, master, sizeof(wrong_master));
    wrong_master[0] ^= 0x01u;
    memset(out, 0x5A, sizeof(out));
    CHECK(fido_keyhandle_unwrap(wrong_master, APP_HASH, handle, out) !=
          FIDO_OK);
    CHECK(all_zero(out, sizeof(out)));
}

static void test_invalid_scalars(void)
{
    uint8_t master[32];
    memset(master, 0x33, sizeof(master));
    test_rng_t rng_state = {.next = 0x01};
    fido_rng_t rng = {.fn = test_rng_cb, .ctx = &rng_state};
    uint8_t handle[64];
    memset(handle, 0xAA, sizeof(handle));

    uint8_t zero[32];
    memset(zero, 0, sizeof(zero));
    CHECK(fido_keyhandle_wrap(master, APP_HASH, zero, &rng, handle) !=
          FIDO_OK);
    CHECK(all_zero(handle, sizeof(handle)));

    uint8_t too_big[32];
    memset(too_big, 0xFF, sizeof(too_big));
    memset(handle, 0xAA, sizeof(handle));
    CHECK(fido_keyhandle_wrap(master, APP_HASH, too_big, &rng, handle) !=
          FIDO_OK);
    CHECK(all_zero(handle, sizeof(handle)));

    /* Valid P-256 order - 1 is accepted, P-256 order itself is rejected. */
    uint8_t n_minus_1[32] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xBC, 0xE6, 0xFA, 0xAD, 0xA7, 0x17, 0x9E, 0x84,
        0xF3, 0xB9, 0xCA, 0xC2, 0xFC, 0x63, 0x25, 0x50,
    };
    /* Subtract one: ...2550 -> ...254f. */
    n_minus_1[31] = 0x4F;
    CHECK(fido_ec_validate_scalar(n_minus_1) == FIDO_OK);
    CHECK(fido_keyhandle_wrap(master, APP_HASH, n_minus_1, &rng, handle) ==
          FIDO_OK);
    uint8_t scalar_out[32];
    CHECK(fido_keyhandle_unwrap(master, APP_HASH, handle, scalar_out) ==
          FIDO_OK);
    CHECK(memcmp(scalar_out, n_minus_1, sizeof(scalar_out)) == 0);

    uint8_t order[32] = {
        0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
        0xBC, 0xE6, 0xFA, 0xAD, 0xA7, 0x17, 0x9E, 0x84,
        0xF3, 0xB9, 0xCA, 0xC2, 0xFC, 0x63, 0x25, 0x51,
    };
    CHECK(fido_ec_validate_scalar(order) != FIDO_OK);
    memset(handle, 0xAA, sizeof(handle));
    CHECK(fido_keyhandle_wrap(master, APP_HASH, order, &rng, handle) !=
          FIDO_OK);
    CHECK(all_zero(handle, sizeof(handle)));
    uint8_t out[32];
    memset(out, 0x5A, sizeof(out));
    CHECK(fido_keyhandle_unwrap(master, APP_HASH, EXPECTED_HANDLE, out) !=
          FIDO_OK); /* wrong master/app relative to vector? master all 0x33 */
    CHECK(all_zero(out, sizeof(out)));
}

static int fail_rng(void *ctx, uint8_t *out, size_t len)
{
    (void)ctx;
    (void)out;
    (void)len;
    return -1;
}

static void test_rng_failure_zeroizes(void)
{
    uint8_t master[32];
    uint8_t scalar[32];
    memset(master, 0x11, sizeof(master));
    memset(scalar, 0x22, sizeof(scalar));
    fido_rng_t rng = {.fn = fail_rng, .ctx = NULL};
    uint8_t handle[64];
    memset(handle, 0xAA, sizeof(handle));
    CHECK(fido_keyhandle_wrap(master, APP_HASH, scalar, &rng, handle) !=
          FIDO_OK);
    CHECK(all_zero(handle, sizeof(handle)));
}

int main(void)
{
    test_fixed_vector_and_roundtrip();
    test_tamper_every_field();
    test_invalid_scalars();
    test_rng_failure_zeroizes();
    if (failures > 0) {
        fprintf(stderr, "FIDO key handle tests failed: %d\n", failures);
        return 1;
    }
    printf("PASS FIDO key handle wrap/unwrap tests\n");
    return 0;
}
