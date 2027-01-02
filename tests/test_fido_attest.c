/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host tests for the per-device attestation key wrap and self-signed X.509 v3
 * certificate generation/validation.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <mbedtls/asn1.h>
#include <mbedtls/ecp.h>
#include <mbedtls/md.h>
#include <mbedtls/oid.h>
#include <mbedtls/pk.h>
#include <mbedtls/x509.h>
#include <mbedtls/x509_crt.h>

#include "fido_attest.h"
#include "fido_common.h"
#include "fido_crypto.h"

static int failures;

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                     \
        }                                                                   \
    } while (0)

typedef struct {
    uint32_t state;
    uint8_t fixed[16];
    size_t fixed_len;
    size_t fixed_pos;
} test_rng_t;

static int test_rng_cb(void *ctx, uint8_t *out, size_t len)
{
    test_rng_t *rng = (test_rng_t *)ctx;
    for (size_t i = 0; i < len; i++) {
        if (rng->fixed_len > 0u) {
            out[i] = rng->fixed[rng->fixed_pos % rng->fixed_len];
            rng->fixed_pos++;
        } else {
            rng->state = rng->state * 1664525u + 1013904223u;
            out[i] = (uint8_t)(rng->state >> 24);
        }
    }
    return 0;
}

/* Independently computed (Python cryptography AESGCM):
 * master = 00..1f, scalar = 80..9f, nonce = c0..cb. */
static const uint8_t EXPECTED_ATT_BLOB[64] = {
    0x46, 0x41, 0x01, 0x01, 0xc0, 0xc1, 0xc2, 0xc3,
    0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xcb,
    0xef, 0x6f, 0x21, 0xaa, 0x4f, 0x44, 0x37, 0x7f,
    0xec, 0x13, 0x8c, 0xe7, 0xa3, 0xc6, 0xee, 0xdc,
    0x08, 0x62, 0x6d, 0x08, 0x82, 0x2a, 0xcc, 0x57,
    0x0e, 0xc9, 0x39, 0x2b, 0xed, 0x20, 0x32, 0xe5,
    0x9f, 0x8f, 0xa0, 0x41, 0xe6, 0xef, 0x6b, 0x7f,
    0x8b, 0x56, 0xe1, 0x4d, 0xd9, 0xff, 0x8b, 0x2d,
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

static void test_wrap_fixed_vector(void)
{
    uint8_t master[32];
    uint8_t scalar[32];
    for (size_t i = 0; i < 32; i++) {
        master[i] = (uint8_t)i;
        scalar[i] = (uint8_t)(0x80u + i);
    }
    uint8_t nonce[12];
    for (size_t i = 0; i < 12; i++) {
        nonce[i] = (uint8_t)(0xc0u + i);
    }
    test_rng_t rng_state = {.fixed_len = 12};
    memcpy(rng_state.fixed, nonce, sizeof(nonce));
    fido_rng_t rng = {.fn = test_rng_cb, .ctx = &rng_state};

    uint8_t blob[FIDO_ATT_KEY_SIZE];
    CHECK(fido_attest_wrap_key(master, scalar, &rng, blob) == FIDO_OK);
    CHECK(memcmp(blob, EXPECTED_ATT_BLOB, sizeof(blob)) == 0);

    uint8_t out[32];
    memset(out, 0xAA, sizeof(out));
    CHECK(fido_attest_unwrap_key(master, blob, out) == FIDO_OK);
    CHECK(memcmp(out, scalar, sizeof(out)) == 0);

    /* Every single-byte tamper fails GCM/header validation and zeroizes. */
    for (size_t off = 0; off < sizeof(blob); off++) {
        uint8_t bad[64];
        memcpy(bad, blob, sizeof(bad));
        bad[off] ^= 0x01u;
        memset(out, 0x5A, sizeof(out));
        CHECK(fido_attest_unwrap_key(master, bad, out) != FIDO_OK);
        CHECK(all_zero(out, sizeof(out)));
    }
    uint8_t wrong_master[32];
    memcpy(wrong_master, master, sizeof(wrong_master));
    wrong_master[31] ^= 0x01u;
    memset(out, 0x5A, sizeof(out));
    CHECK(fido_attest_unwrap_key(wrong_master, blob, out) != FIDO_OK);
    CHECK(all_zero(out, sizeof(out)));
}

static void check_cert_fields(const uint8_t *cert, size_t cert_len,
                              const uint8_t *master, const uint8_t *blob,
                              const fido_rng_t *rng)
{
    CHECK(cert_len > 0u && cert_len <= FIDO_ATT_CERT_MAX);
    mbedtls_x509_crt crt;
    mbedtls_x509_crt_init(&crt);
    CHECK(mbedtls_x509_crt_parse_der(&crt, cert, cert_len) == 0);
    CHECK(crt.raw.len == cert_len);
    CHECK(crt.version == 3);
    CHECK(crt.subject_raw.len == crt.issuer_raw.len);
    CHECK(memcmp(crt.subject_raw.p, crt.issuer_raw.p, crt.subject_raw.len) ==
          0);

    char dn[160];
    CHECK(mbedtls_x509_dn_gets(dn, sizeof(dn), &crt.subject) > 0);
    CHECK(strcmp(dn, "O=ESP32 Keyboard, CN=ESP32-S3 FIDO U2F Attestation") ==
          0);

    CHECK(crt.valid_from.year == 2026 && crt.valid_from.mon == 1 &&
          crt.valid_from.day == 1 && crt.valid_from.hour == 0 &&
          crt.valid_from.min == 0 && crt.valid_from.sec == 0);
    CHECK(crt.valid_to.year == 2046 && crt.valid_to.mon == 1 &&
          crt.valid_to.day == 1 && crt.valid_to.hour == 0 &&
          crt.valid_to.min == 0 && crt.valid_to.sec == 0);

    CHECK(crt.serial.len > 0u && crt.serial.len <= 8u);
    bool serial_nonzero = false;
    for (size_t i = 0; i < crt.serial.len; i++) {
        if (crt.serial.p[i] != 0u) {
            serial_nonzero = true;
        }
    }
    CHECK(serial_nonzero);
    CHECK((crt.serial.p[0] & 0x80u) == 0u);

    CHECK((crt.MBEDTLS_PRIVATE(ext_types) &
           MBEDTLS_X509_EXT_BASIC_CONSTRAINTS) != 0);
    CHECK(crt.MBEDTLS_PRIVATE(ca_istrue) == 0);
    CHECK((crt.MBEDTLS_PRIVATE(ext_types) & MBEDTLS_X509_EXT_KEY_USAGE) != 0);
    CHECK(crt.MBEDTLS_PRIVATE(key_usage) ==
          MBEDTLS_X509_KU_DIGITAL_SIGNATURE);
    CHECK(crt.MBEDTLS_PRIVATE(sig_md) == MBEDTLS_MD_SHA256);

    /* Independent self-signature verification with the parsed cert key. */
    uint8_t digest[32];
    const mbedtls_md_info_t *md =
        mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    CHECK(md != NULL && mbedtls_md(md, crt.tbs.p, crt.tbs.len, digest) == 0);
    CHECK(mbedtls_pk_verify(&crt.pk, crt.MBEDTLS_PRIVATE(sig_md), digest,
                            sizeof(digest), crt.MBEDTLS_PRIVATE(sig).p,
                            crt.MBEDTLS_PRIVATE(sig).len) == 0);

    /* Cert public key matches the unwrapped attestation scalar. */
    uint8_t scalar[32];
    CHECK(fido_attest_unwrap_key(master, blob, scalar) == FIDO_OK);
    uint8_t derived[FIDO_P256_PUBKEY_SIZE];
    CHECK(fido_ec_pubkey_from_scalar(scalar, derived, rng) == FIDO_OK);
    mbedtls_ecp_keypair *ec = mbedtls_pk_ec(crt.pk);
    CHECK(ec != NULL);
    uint8_t cert_pub[FIDO_P256_PUBKEY_SIZE];
    size_t olen = 0;
    CHECK(ec != NULL &&
          mbedtls_ecp_write_public_key(ec, MBEDTLS_ECP_PF_UNCOMPRESSED,
                                       &olen, cert_pub, sizeof(cert_pub)) == 0);
    CHECK(olen == sizeof(cert_pub));
    CHECK(memcmp(derived, cert_pub, sizeof(derived)) == 0);

    /* Our validator must accept the same certificate. */
    CHECK(fido_attest_validate(cert, cert_len, master, blob, rng) == FIDO_OK);
    /* Re-validating the same stored certificate must succeed deterministically
     * (REGISTER returns the same cert every time until reset). */
    CHECK(fido_attest_validate(cert, cert_len, master, blob, rng) == FIDO_OK);

    fido_zeroize(scalar, sizeof(scalar));
    fido_zeroize(derived, sizeof(derived));
    mbedtls_x509_crt_free(&crt);
}

static void test_create_and_validate(void)
{
    uint8_t master[32];
    for (size_t i = 0; i < 32; i++) {
        master[i] = (uint8_t)(i * 3u + 7u);
    }
    test_rng_t rng_state = {.state = 0x12345678u};
    fido_rng_t rng = {.fn = test_rng_cb, .ctx = &rng_state};

    uint8_t blob[FIDO_ATT_KEY_SIZE];
    uint8_t cert[FIDO_ATT_CERT_MAX];
    uint16_t cert_len = 0;
    CHECK(fido_attest_create_identity(master, &rng, blob, cert, &cert_len) ==
          FIDO_OK);
    CHECK(cert_len > 0u && cert_len <= FIDO_ATT_CERT_MAX);
    check_cert_fields(cert, cert_len, master, blob, &rng);

    /* A second identity (different RNG seed) uses a different key and cert;
     * cross-validation fails closed. */
    test_rng_t rng2_state = {.state = 0xCAFEBABEu};
    fido_rng_t rng2 = {.fn = test_rng_cb, .ctx = &rng2_state};
    uint8_t blob2[FIDO_ATT_KEY_SIZE];
    uint8_t cert2[FIDO_ATT_CERT_MAX];
    uint16_t cert2_len = 0;
    CHECK(fido_attest_create_identity(master, &rng2, blob2, cert2,
                                      &cert2_len) == FIDO_OK);
    CHECK(cert2_len > 0u && cert2_len <= FIDO_ATT_CERT_MAX);
    CHECK(memcmp(blob, blob2, sizeof(blob)) != 0);
    CHECK(cert_len != cert2_len ||
          memcmp(cert, cert2, cert_len) != 0);
    CHECK(fido_attest_validate(cert, cert_len, master, blob, &rng) ==
          FIDO_OK);
    CHECK(fido_attest_validate(cert2, cert2_len, master, blob2, &rng2) ==
          FIDO_OK);
    CHECK(fido_attest_validate(cert2, cert2_len, master, blob, &rng) !=
          FIDO_OK);

    /* Corrupt certificate variants fail closed. */
    uint8_t bad_cert[FIDO_ATT_CERT_MAX + 2u];
    memcpy(bad_cert, cert, cert_len);
    bad_cert[cert_len - 1u] ^= 0x01u;
    CHECK(fido_attest_validate(bad_cert, cert_len, master, blob, &rng) !=
          FIDO_OK);
    bad_cert[cert_len - 1u] ^= 0x01u;
    bad_cert[10] ^= 0x01u;
    CHECK(fido_attest_validate(bad_cert, cert_len, master, blob, &rng) !=
          FIDO_OK);
    memset(bad_cert, 0, sizeof(bad_cert));
    memcpy(bad_cert, cert, cert_len);
    CHECK(fido_attest_validate(bad_cert, cert_len - 1u, master, blob, &rng) !=
          FIDO_OK);
    CHECK(fido_attest_validate(bad_cert, 0u, master, blob, &rng) != FIDO_OK);
    CHECK(fido_attest_validate(bad_cert, FIDO_ATT_CERT_MAX + 1u, master, blob,
                               &rng) != FIDO_OK);
    /* Trailing byte after a valid DER certificate is rejected. */
    bad_cert[cert_len] = 0x00u;
    CHECK(fido_attest_validate(bad_cert, cert_len + 1u, master, blob, &rng) !=
          FIDO_OK);
    /* Wrong master key rejects the wrapped att key. */
    uint8_t wrong_master[32];
    memcpy(wrong_master, master, sizeof(wrong_master));
    wrong_master[0] ^= 0x01u;
    CHECK(fido_attest_validate(cert, cert_len, wrong_master, blob, &rng) !=
          FIDO_OK);
    /* Tampered wrapped att key rejects. */
    uint8_t bad_blob[FIDO_ATT_KEY_SIZE];
    memcpy(bad_blob, blob, sizeof(bad_blob));
    bad_blob[40] ^= 0x01u;
    CHECK(fido_attest_validate(cert, cert_len, master, bad_blob, &rng) !=
          FIDO_OK);
}

int main(void)
{
    test_wrap_fixed_vector();
    test_create_and_validate();
    if (failures > 0) {
        fprintf(stderr, "FIDO attestation tests failed: %d\n", failures);
        return 1;
    }
    printf("PASS FIDO attestation key/certificate tests\n");
    return 0;
}
