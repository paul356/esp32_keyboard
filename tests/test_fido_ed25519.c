/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host tests for the self-contained RFC 8032 Ed25519 implementation.
 * RFC 8032 vectors 1-3 plus independently generated (Python cryptography)
 * vectors for SHA-512 block boundary message lengths.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "fido_ed25519.h"

static int failures;

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                     \
        }                                                                   \
    } while (0)

static size_t hex_to_bytes(const char *hex, uint8_t *out, size_t cap)
{
    size_t n = strlen(hex);
    if (n % 2u != 0u || n / 2u > cap) {
        return 0u;
    }
    for (size_t i = 0; i < n / 2u; i++) {
        unsigned v = 0u;
        for (unsigned j = 0; j < 2u; j++) {
            char c = hex[2u * i + j];
            v <<= 4;
            if (c >= '0' && c <= '9') {
                v |= (unsigned)(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                v |= (unsigned)(c - 'a' + 10);
            } else {
                return 0u;
            }
        }
        out[i] = (uint8_t)v;
    }
    return n / 2u;
}

static void fill_msg(uint8_t *out, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        out[i] = (uint8_t)((i * 7u + 3u) & 0xFFu);
    }
}

static void test_rfc8032_vector(const char *seed_hex, const char *pub_hex,
                                const char *msg_hex, const char *sig_hex)
{
    uint8_t seed[32];
    uint8_t want_pub[32];
    uint8_t msg[64];
    uint8_t want_sig[64];
    uint8_t pub[32];
    uint8_t sig[64];
    CHECK(hex_to_bytes(seed_hex, seed, sizeof(seed)) == 32u);
    CHECK(hex_to_bytes(pub_hex, want_pub, sizeof(want_pub)) == 32u);
    size_t msg_len = hex_to_bytes(msg_hex, msg, sizeof(msg));
    CHECK(msg_len * 2u == strlen(msg_hex));
    CHECK(hex_to_bytes(sig_hex, want_sig, sizeof(want_sig)) == 64u);

    CHECK(fido_ed25519_public_key(seed, pub) == 0);
    CHECK(memcmp(pub, want_pub, 32u) == 0);
    CHECK(fido_ed25519_sign(seed, msg, msg_len, sig) == 0);
    CHECK(memcmp(sig, want_sig, 64u) == 0);
    CHECK(fido_ed25519_verify(pub, msg, msg_len, sig) == 0);

    /* Tampered signature, message and public key must be rejected. */
    sig[0] ^= 0x01u;
    CHECK(fido_ed25519_verify(pub, msg, msg_len, sig) != 0);
    sig[0] ^= 0x01u;
    if (msg_len > 0u) {
        msg[0] ^= 0x01u;
        CHECK(fido_ed25519_verify(pub, msg, msg_len, sig) != 0);
        msg[0] ^= 0x01u;
    }
    pub[0] ^= 0x01u;
    CHECK(fido_ed25519_verify(pub, msg, msg_len, sig) != 0);
}

static void test_seed_11_vectors(void)
{
    static const uint8_t seed[32] = {
        0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11,
        0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11,
        0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11,
        0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x11,
    };
    static const char *const want_pub_hex =
        "d04ab232742bb4ab3a1368bd4615e4e6d0224ab71a016baf8520a332c9778737";
    static const struct {
        size_t len;
        const char *sig_hex;
    } cases[] = {
        {0u,
         "d893e31c5518c521925f89c9d9ebb7ee928a1bbc2be1393b6db3a2d46cae459b"
         "1da6ba81b22c482c471efddb2b87f5f4ec649329e2689f4ad6240d0d96bef100"},
        {1u,
         "60759e5abd1a9f3ca67c72d0a39ba1f1862110a78dea6789011629b1936b0e4a"
         "c3d97b6dff3485316802687ad0a35bb1eb4839618a4df9b14ee77efa36e7f603"},
        {32u,
         "d02276704cddb0db915665f101362c686daf53504e01cb6134b7f5c88f63b928"
         "bdaff06f55d6b71853cb601b2b9478c8637518316078ef0412807ab86d6c140c"},
        {111u,
         "cfa42d75038907d6b14b04f0b048b4ab6e2fcd8e81bfe5a2f38bc0e3b736a664"
         "6743b1ca3781de2e04e9d4dc03b932c94e808352a1d3ebf2e6e6493165535c0a"},
        {112u,
         "e92bda6d9b4386e65b4748f8e340d118dd959493dcd88f79c32650349ec1d1b1"
         "521e630356f04e687ea779ca892a833060892f8373cbadc9947d9cdb7442df02"},
        {128u,
         "0d1c4be0888f58b406e9f497a1fc72c4d406662c325133f83f92359464990369"
         "c00f1722bbea6e119f53022154e8839f00d9cc834bbc5b41a62a5c74008d360c"},
        {129u,
         "ce24b2fcab00c6607522d538524d95478fbb6b57c6709c973d6792aad8c7a093"
         "c1edcefcacc1fbaf12eb59cf9bb759f88ffb93900ebb05831112ea46431fa903"},
        {300u,
         "12ab76474d46654ea9904612c9ce88ecf2cb18df217428b34a93c2b6d48005e7"
         "47201879d5dad61e81a46b2bbb9ecb3d3aa3d00df96c0506c8d243fb5fe3dd05"},
    };
    uint8_t want_pub[32];
    uint8_t pub[32];
    uint8_t msg[300];
    uint8_t sig[64];
    uint8_t want_sig[64];
    CHECK(hex_to_bytes(want_pub_hex, want_pub, sizeof(want_pub)) == 32u);
    CHECK(fido_ed25519_public_key(seed, pub) == 0);
    CHECK(memcmp(pub, want_pub, 32u) == 0);
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        size_t len = cases[i].len;
        fill_msg(msg, len);
        CHECK(hex_to_bytes(cases[i].sig_hex, want_sig, sizeof(want_sig)) ==
              64u);
        CHECK(fido_ed25519_sign(seed, msg, len, sig) == 0);
        CHECK(memcmp(sig, want_sig, 64u) == 0);
        CHECK(fido_ed25519_verify(pub, msg, len, sig) == 0);
    }
}

static void verify_hex_rejects(const char *pub_hex, const char *msg_hex,
                               const char *sig_hex)
{
    uint8_t pub[32];
    uint8_t msg[16];
    uint8_t sig[64];
    CHECK(hex_to_bytes(pub_hex, pub, sizeof(pub)) == 32u);
    size_t msg_len = hex_to_bytes(msg_hex, msg, sizeof(msg));
    CHECK(msg_len * 2u == strlen(msg_hex));
    CHECK(hex_to_bytes(sig_hex, sig, sizeof(sig)) == 64u);
    CHECK(fido_ed25519_verify(pub, msg, msg_len, sig) != 0);
}

static void test_strict_verification(void)
{
    static const char *const ID =
        "0100000000000000000000000000000000000000000000000000000000000000";
    static const char *const NONCANON_ID =
        "eeffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f";
    static const char *const SIGNBIT_ID =
        "0100000000000000000000000000000000000000000000000000000000000080";
    static const char *const BASE =
        "5866666666666666666666666666666666666666666666666666666666666666";
    static const char *const ORDER2 =
        "ecffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f";
    static const char *const ORDER4_SIGN1 =
        "0000000000000000000000000000000000000000000000000000000000000080";
    static const char *const ORDER8 =
        "c7176a703d4dd84fba3c0b760d10670f2a2053fa2c39ccc64ec7fd7792ac037a";
    static const char *const FORGED_R_B =
        "5866666666666666666666666666666666666666666666666666666666666666"
        "0100000000000000000000000000000000000000000000000000000000000000";

    /* Canonical identity public key with R=B, S=1: would pass without the
     * small-order A rejection. */
    verify_hex_rejects(ID, "", FORGED_R_B);
    /* Non-canonical identity y=p+1 (reduces to identity mod p). */
    verify_hex_rejects(NONCANON_ID, "", FORGED_R_B);
    /* y=1 with sign bit set: x=0 has no negative distinct encoding. */
    verify_hex_rejects(SIGNBIT_ID, "", FORGED_R_B);

    /* Small-order R with valid non-small-order A=B: pre-fix equation
     * [S]B = R + kA holds with S=k; strict verification must reject R. */
    verify_hex_rejects(
        BASE, "",
        "0100000000000000000000000000000000000000000000000000000000000000"
        "7f24ddda4b8f2d7478a694491c798d969e36c39cf94f4f1fba07211f44cb2b09");
    /* Non-canonical R (y=p+1) with the same forged structure. */
    verify_hex_rejects(
        BASE, "",
        "eeffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f"
        "58d453ec84dba31cfaf6deefdf3bb44b935052b9ef89d0fdbf032368e620160b");

    /* Small-order public keys A with R=A, S=0 and message chosen so the
     * pre-fix equation (1+k)A == identity holds modulo the point order. */
    verify_hex_rejects(ORDER2, "00000000",
                       "ecffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f"
                       "0000000000000000000000000000000000000000000000000000000000000000");
    verify_hex_rejects(ORDER4_SIGN1, "02000000",
                       "0000000000000000000000000000000000000000000000000000000000000080"
                       "0000000000000000000000000000000000000000000000000000000000000000");
    verify_hex_rejects(ORDER8, "08000000",
                       "c7176a703d4dd84fba3c0b760d10670f2a2053fa2c39ccc64ec7fd7792ac037a"
                       "0000000000000000000000000000000000000000000000000000000000000000");
}

static void test_invalid_inputs(void)
{
    uint8_t seed[32];
    uint8_t pub[32];
    uint8_t sig[64];
    uint8_t msg[4] = {1, 2, 3, 4};
    memset(seed, 0x22, sizeof(seed));
    memset(pub, 0, sizeof(pub));
    memset(sig, 0, sizeof(sig));
    CHECK(fido_ed25519_public_key(NULL, pub) != 0);
    CHECK(fido_ed25519_public_key(seed, NULL) != 0);
    CHECK(fido_ed25519_sign(NULL, msg, sizeof(msg), sig) != 0);
    CHECK(fido_ed25519_sign(seed, NULL, 1u, sig) != 0);
    CHECK(fido_ed25519_sign(seed, msg, sizeof(msg), NULL) != 0);
    CHECK(fido_ed25519_verify(NULL, msg, sizeof(msg), sig) != 0);
    CHECK(fido_ed25519_verify(pub, msg, sizeof(msg), NULL) != 0);
    /* S = L (non-canonical scalar) must be rejected. */
    static const uint8_t order_l[32] = {
        0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58,
        0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10,
    };
    uint8_t bad_sig[64];
    memset(bad_sig, 0, sizeof(bad_sig));
    memcpy(bad_sig + 32u, order_l, 32u);
    /* Identity-encoded R plus S=L must be rejected. */
    bad_sig[0] = 0x01u;
    CHECK(fido_ed25519_verify(pub, msg, sizeof(msg), bad_sig) != 0);

    /* S = L + 1 is also non-canonical. */
    uint8_t s_l_plus_one[32];
    memcpy(s_l_plus_one, order_l, sizeof(s_l_plus_one));
    unsigned carry = 1u;
    for (size_t i = 0; i < sizeof(s_l_plus_one); i++) {
        unsigned v = (unsigned)s_l_plus_one[i] + carry;
        s_l_plus_one[i] = (uint8_t)v;
        carry = v >> 8;
    }
    memcpy(bad_sig + 32u, s_l_plus_one, 32u);
    CHECK(fido_ed25519_verify(pub, msg, sizeof(msg), bad_sig) != 0);
}

int main(void)
{
    test_rfc8032_vector(
        "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
        "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a",
        "", "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155"
            "5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b");
    test_rfc8032_vector(
        "4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb",
        "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c",
        "72", "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da"
              "085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00");
    test_rfc8032_vector(
        "c5aa8df43f9f837bedb7442f31dcb7b166d38535076f094b85ce3a2e0b4458f7",
        "fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025",
        "af82",
        "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac"
        "18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a");
    test_seed_11_vectors();
    test_strict_verification();
    test_invalid_inputs();
    if (failures > 0) {
        fprintf(stderr, "FIDO Ed25519 tests failed: %d\n", failures);
        return 1;
    }
    printf("FIDO Ed25519 tests passed\n");
    return 0;
}
