/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Host tests for the pure-C CTAP2 engine and non-resident credential handle.
 * Expected cryptographic outputs are independent vectors generated with
 * Python cryptography 38 (Ed25519, P-256 ECDH, SHA-256, AES-CBC, HMAC).
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "fido_ctap2.h"
#include "fido_ctap2_cbor.h"
#include "fido_ctap2_crypto.h"
#include "fido_ctap2_cred.h"
#include "fido_crypto.h"
#include "fido_ed25519.h"

static int failures;

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                     \
        }                                                                   \
    } while (0)

static size_t hex_decode(const char *hex, uint8_t *out, size_t cap)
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

static void fill_pattern(uint8_t *out, size_t len, uint8_t value)
{
    memset(out, value, len);
}

static bool same_text(const char *s, size_t n, const char *want)
{
    size_t wlen = strlen(want);
    return n == wlen && memcmp(s, want, wlen) == 0;
}

/* ------------------------------------------------------------------------- */
/* Independent CBOR request builder (manual canonical key order).            */
/* ------------------------------------------------------------------------- */

typedef struct {
    uint8_t b[2048];
    size_t n;
    int err;
} obuf;

static void o_raw(obuf *c, const uint8_t *data, size_t len)
{
    if (len > sizeof(c->b) - c->n) {
        c->err = 1;
        return;
    }
    memcpy(c->b + c->n, data, len);
    c->n += len;
}

static void o_head(obuf *c, uint8_t major, uint64_t v)
{
    uint8_t t[9];
    size_t n = 0u;
    if (v < 24u) {
        t[0] = (uint8_t)((major << 5) | v);
        n = 1u;
    } else if (v <= 0xFFu) {
        t[0] = (uint8_t)((major << 5) | 24u);
        t[1] = (uint8_t)v;
        n = 2u;
    } else if (v <= 0xFFFFu) {
        t[0] = (uint8_t)((major << 5) | 25u);
        t[1] = (uint8_t)(v >> 8);
        t[2] = (uint8_t)v;
        n = 3u;
    } else {
        t[0] = (uint8_t)((major << 5) | 26u);
        t[1] = (uint8_t)(v >> 24);
        t[2] = (uint8_t)(v >> 16);
        t[3] = (uint8_t)(v >> 8);
        t[4] = (uint8_t)v;
        n = 5u;
    }
    o_raw(c, t, n);
}

static void o_uint(obuf *c, uint64_t v)
{
    o_head(c, 0u, v);
}

static void o_int(obuf *c, int64_t v)
{
    if (v >= 0) {
        o_head(c, 0u, (uint64_t)v);
    } else {
        o_head(c, 1u, (uint64_t)(-(v + 1)));
    }
}

static void o_bytes(obuf *c, const uint8_t *data, size_t len)
{
    o_head(c, 2u, len);
    o_raw(c, data, len);
}

static void o_text(obuf *c, const char *text)
{
    size_t len = strlen(text);
    o_head(c, 3u, len);
    o_raw(c, (const uint8_t *)text, len);
}

static void o_bool(obuf *c, int value)
{
    uint8_t t = value ? 0xF5u : 0xF4u;
    o_raw(c, &t, 1u);
}

static void o_arr(obuf *c, size_t count)
{
    o_head(c, 4u, count);
}

static void o_map(obuf *c, size_t count)
{
    o_head(c, 5u, count);
}

static void o_rp(obuf *c, const char *rp)
{
    o_map(c, 1u);
    o_text(c, "id");
    o_text(c, rp);
}

static void o_user(obuf *c)
{
    static const uint8_t user_id[16] = {0, 1, 2, 3, 4, 5, 6, 7,
                                        8, 9, 10, 11, 12, 13, 14, 15};
    o_map(c, 1u);
    o_text(c, "id");
    o_bytes(c, user_id, sizeof(user_id));
}

static void o_pubkey_params(obuf *c, const int64_t *algs, size_t count)
{
    o_arr(c, count);
    for (size_t i = 0; i < count; i++) {
        o_map(c, 2u);
        o_text(c, "alg");
        o_int(c, algs[i]);
        o_text(c, "type");
        o_text(c, "public-key");
    }
}

static void o_descriptor(obuf *c, const uint8_t *id, size_t id_len)
{
    o_map(c, 2u);
    o_text(c, "id");
    o_bytes(c, id, id_len);
    o_text(c, "type");
    o_text(c, "public-key");
}

static void o_cose_key(obuf *c, const uint8_t *pub65, int64_t alg)
{
    o_map(c, 5u);
    o_uint(c, 1u);
    o_uint(c, 2u);
    o_uint(c, 3u);
    o_int(c, alg);
    o_int(c, -1);
    o_uint(c, 1u);
    o_int(c, -2);
    o_bytes(c, pub65 + 1u, 32u);
    o_int(c, -3);
    o_bytes(c, pub65 + 33u, 32u);
}

static void o_hmac_ext(obuf *c, const uint8_t *plat_pub,
                       const uint8_t *salt_enc, size_t salt_enc_len,
                       const uint8_t *salt_auth, size_t salt_auth_len,
                       int include_protocol, uint64_t protocol)
{
    o_map(c, 1u);
    o_text(c, "hmac-secret");
    o_map(c, include_protocol ? 4u : 3u);
    o_uint(c, 1u);
    o_cose_key(c, plat_pub, -25);
    o_uint(c, 2u);
    o_bytes(c, salt_enc, salt_enc_len);
    o_uint(c, 3u);
    o_bytes(c, salt_auth, salt_auth_len);
    if (include_protocol) {
        o_uint(c, 4u);
        o_uint(c, protocol);
    }
}

static void o_hmac_ext_bad_cose(obuf *c, int64_t kty, int64_t alg,
                                int64_t crv, const uint8_t *x, size_t x_len,
                                const uint8_t *y, size_t y_len,
                                const uint8_t *salt_enc, size_t salt_enc_len,
                                const uint8_t *salt_auth, size_t salt_auth_len)
{
    o_map(c, 1u);
    o_text(c, "hmac-secret");
    o_map(c, 3u);
    o_uint(c, 1u);
    o_map(c, 5u);
    o_uint(c, 1u);
    o_int(c, kty);
    o_uint(c, 3u);
    o_int(c, alg);
    o_int(c, -1);
    o_int(c, crv);
    o_int(c, -2);
    o_bytes(c, x, x_len);
    o_int(c, -3);
    o_bytes(c, y, y_len);
    o_uint(c, 2u);
    o_bytes(c, salt_enc, salt_enc_len);
    o_uint(c, 3u);
    o_bytes(c, salt_auth, salt_auth_len);
}

static const uint8_t CDH[32] = {
    0x33, 0x33, 0x33, 0x33, 0x33, 0x33, 0x33, 0x33,
    0x33, 0x33, 0x33, 0x33, 0x33, 0x33, 0x33, 0x33,
    0x33, 0x33, 0x33, 0x33, 0x33, 0x33, 0x33, 0x33,
    0x33, 0x33, 0x33, 0x33, 0x33, 0x33, 0x33, 0x33,
};

static void build_mc(obuf *c, const char *rp, const int64_t *algs,
                     size_t alg_count, int hmac, const uint8_t *exclude,
                     size_t exclude_len)
{
    size_t map_count = 4u + (hmac ? 1u : 0u) +
                       (exclude != NULL ? 1u : 0u);
    memset(c, 0, sizeof(*c));
    o_uint(c, FIDO_CTAP2_CMD_MAKE_CREDENTIAL);
    o_map(c, map_count);
    o_uint(c, 1u);
    o_bytes(c, CDH, sizeof(CDH));
    o_uint(c, 2u);
    o_rp(c, rp);
    o_uint(c, 3u);
    o_user(c);
    o_uint(c, 4u);
    o_pubkey_params(c, algs, alg_count);
    if (exclude != NULL) {
        o_uint(c, 5u);
        o_arr(c, 1u);
        o_descriptor(c, exclude, exclude_len);
    }
    if (hmac) {
        o_uint(c, 6u);
        o_map(c, 1u);
        o_text(c, "hmac-secret");
        o_bool(c, 1);
    }
}

static void build_ga(obuf *c, const char *rp, const uint8_t *allow_id,
                     size_t allow_id_len, int empty_allow, const uint8_t *ext,
                     size_t ext_len)
{
    int include_allow = (allow_id != NULL || empty_allow);
    size_t map_count = 2u + (include_allow ? 1u : 0u) +
                       (ext != NULL ? 1u : 0u);
    memset(c, 0, sizeof(*c));
    o_uint(c, FIDO_CTAP2_CMD_GET_ASSERTION);
    o_map(c, map_count);
    o_uint(c, 1u);
    o_text(c, rp);
    o_uint(c, 2u);
    o_bytes(c, CDH, sizeof(CDH));
    if (include_allow) {
        o_uint(c, 3u);
        if (empty_allow) {
            o_arr(c, 0u);
        } else {
            o_arr(c, 1u);
            o_descriptor(c, allow_id, allow_id_len);
        }
    }
    if (ext != NULL) {
        o_uint(c, 4u);
        o_raw(c, ext, ext_len);
    }
}

static void build_clientpin(obuf *c, int include_protocol, uint64_t protocol,
                            uint64_t subcommand)
{
    memset(c, 0, sizeof(*c));
    o_uint(c, FIDO_CTAP2_CMD_CLIENT_PIN);
    o_map(c, include_protocol ? 2u : 1u);
    if (include_protocol) {
        o_uint(c, 1u);
        o_uint(c, protocol);
    }
    o_uint(c, 2u);
    o_uint(c, subcommand);
}

/* ------------------------------------------------------------------------- */
/* Test fixture: deterministic RNG, master key, counter callback.            */
/* ------------------------------------------------------------------------- */

static uint8_t g_rng_byte;
static bool g_rng_sequence;
static unsigned g_rng_seq_calls;
static int g_counter_rc;
static uint32_t g_counter_value;
static int g_counter_calls;
static fido_ctap2_key_agreement_t g_key_agreement;

static int fixed_rng(void *ctx, uint8_t *out, size_t len)
{
    (void)ctx;
    uint8_t value = g_rng_byte;
    if (g_rng_sequence) {
        value = (uint8_t)(g_rng_byte + 0x10u * g_rng_seq_calls);
        g_rng_seq_calls++;
    }
    memset(out, value, len);
    return 0;
}

static int counter_cb(void *ctx, uint32_t *value)
{
    (void)ctx;
    g_counter_calls++;
    if (g_counter_rc != FIDO_OK) {
        return g_counter_rc;
    }
    *value = g_counter_value++;
    return FIDO_OK;
}

static uint8_t g_master[32];
static fido_rng_t g_rng = {fixed_rng, NULL};

static fido_ctap2_ctx_t make_ctx(void)
{
    fido_ctap2_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.master_key = g_master;
    ctx.enabled = true;
    ctx.storage_ok = true;
    ctx.rng = g_rng;
    ctx.key_agreement = &g_key_agreement;
    ctx.counter_next = counter_cb;
    ctx.counter_ctx = NULL;
    return ctx;
}

static void setup(void)
{
    memset(g_master, 0xAA, sizeof(g_master));
    g_rng_byte = 0x11;
    g_rng_sequence = false;
    g_rng_seq_calls = 0;
    fido_ctap2_key_agreement_zeroize(&g_key_agreement);
    g_counter_rc = FIDO_OK;
    g_counter_value = 7u;
    g_counter_calls = 0;
}

static void expect_status(fido_ctap2_session_t *s, uint16_t len, uint8_t status)
{
    if (len != 1u || s->response[0] != status) {
        fprintf(stderr, "status check: len=%u got=0x%02x want=0x%02x\n",
                (unsigned)len, (unsigned)s->response[0], (unsigned)status);
        failures++;
    }
}

static void expect_hex(const uint8_t *data, size_t len, const char *hex)
{
    uint8_t want[1024];
    size_t want_len = hex_decode(hex, want, sizeof(want));
    CHECK(want_len == len);
    if (want_len == len) {
        CHECK(memcmp(data, want, len) == 0);
    }
}

static void expect_response_hex(fido_ctap2_session_t *s, const char *hex)
{
    uint16_t len = 0u;
    const uint8_t *resp = fido_ctap2_session_response(s, &len);
    CHECK(resp != NULL);
    if (resp != NULL) {
        expect_hex(resp, len, hex);
    }
}

/* Extract a byte-string member from a CBOR response map. */
static int response_bytes(const uint8_t *resp, uint16_t resp_len,
                          const char *field, const uint8_t **out,
                          size_t *out_len)
{
    if (resp_len < 2u) {
        return -1;
    }
    if (fido_cbor_validate(resp + 1u, resp_len - 1u) != FIDO_CBOR_OK) {
        return -1;
    }
    fido_cbor_reader_t r;
    fido_cbor_reader_init(&r, resp + 1u, resp_len - 1u);
    size_t count = 0u;
    if (fido_cbor_read_map_len(&r, &count) != FIDO_CBOR_OK) {
        return -1;
    }
    for (size_t i = 0; i < count; i++) {
        const char *key = NULL;
        size_t key_len = 0u;
        if (fido_cbor_read_text(&r, &key, &key_len) != FIDO_CBOR_OK) {
            return -1;
        }
        if (key_len == strlen(field) && memcmp(key, field, key_len) == 0) {
            if (fido_cbor_read_bytes(&r, out, out_len) != FIDO_CBOR_OK) {
                return -1;
            }
            return 0;
        }
        if (fido_cbor_skip_item(&r, 1u) != FIDO_CBOR_OK) {
            return -1;
        }
    }
    return -1;
}

/* Expected vectors (independent Python cryptography 38 implementation of
 * CTAP PIN/UV protocol v1 key agreement and hmac-secret, plus Ed25519). */
static const char *const GETINFO_RESP =
    "00aa0181684649444f5f325f3002816b686d61632d7365637265740350455350"
    "333253332d4649444f3230303104a462726bf4627570f5627576f464706c6174"
    "f405191db906810107080818a10981637573620a82a263616c67266474797065"
    "6a7075626c69632d6b6579a263616c672764747970656a7075626c69632d6b65"
    "79";
static const char *const ED_HANDLE_HMAC =
    "463201031111111111111111111111113db4e957bc2237584346923325a6c62c"
    "5bee66be9b2a5af90842d69ba894364476ca1cbd7a9780dba2fcbec07e72f350"
    "4bc1ae64d8185cdc6a809a6369dc9c0560c2ae383ea562db74c759a376561710"
    "3971f595d684567ba7e2f1892fa33ee0a100c4552435a5ed2dd8b5cb74d380c8"
    "e5b3ae31e66e12c583d01b74befd052a11870e4463fdfbfc2581f680edc8d6de"
    "b9";
static const char *const ES_HANDLE_HMAC =
    "463201021111111111111111111111113cb4e957bc2237584346923325a6c62c"
    "5bee66be9b2a5af90842d69ba894364476ca1cbd7a9780dba2fcbec07e72f350"
    "4bc1ae64d8185cdc6a809a6369dc9c0560c2ae383ea562db74c759a376561710"
    "3971f595d684567ba7e2f1892fa33ee0a100c4552435a5ed2dd8b5cb74d380c8"
    "e5b3ae31e66e12c583d01b74befd052a1198b4615f8a4baf57141bb2967edf06"
    "fc";
static const char *const ES_PUB =
    "040217e617f0b6443928278f96999e69a23a4f2c152bdf6d6cdf66e5b80282d4"
    "ed194a7debcb97712d2dda3ca85aa8765a56f45fc758599652f2897c65306e57"
    "94";
static const char *const COSE_ES =
    "a50102032620012158200217e617f0b6443928278f96999e69a23a4f2c152bdf"
    "6d6cdf66e5b80282d4ed225820194a7debcb97712d2dda3ca85aa8765a56f45f"
    "c758599652f2897c65306e5794";
static const char *const MC_RESP =
    "00a363666d74646e6f6e656761747453746d74a0686175746844617461590110"
    "a379a6f6eeafb9a55e378c118034e2751e682fab9f2d30ab13d2125586ce1947"
    "c100000000455350333253332d4649444f3230303100a1463201031111111111"
    "111111111111113db4e957bc2237584346923325a6c62c5bee66be9b2a5af908"
    "42d69ba894364476ca1cbd7a9780dba2fcbec07e72f3504bc1ae64d8185cdc6a"
    "809a6369dc9c0560c2ae383ea562db74c759a3765617103971f595d684567ba7"
    "e2f1892fa33ee0a100c4552435a5ed2dd8b5cb74d380c8e5b3ae31e66e12c583"
    "d01b74befd052a11870e4463fdfbfc2581f680edc8d6deb9a401010327200621"
    "5820d04ab232742bb4ab3a1368bd4615e4e6d0224ab71a016baf8520a332c977"
    "8737a16b686d61632d736563726574f5";
static const char *const MC_RESP_NOHMAC =
    "00a363666d74646e6f6e656761747453746d74a0686175746844617461590102"
    "a379a6f6eeafb9a55e378c118034e2751e682fab9f2d30ab13d2125586ce1947"
    "4100000000455350333253332d4649444f3230303100a1463201031111111111"
    "111111111111113db4e957bc2237584346923325a6c62c5bee66be9b2a5af908"
    "42d69ba894364476ca1cbd7a9780dba2fcbec07e72f3504bc1ae64d8185cdc6a"
    "809a6369dc9c0560c2ae383ea562db74c759a3765617103971f595d684567ba7"
    "e2f1892fa33ee0a100c4552435a5ed2dd8b5cb74d380c8e5b3ae31e66e12c583"
    "d01b74befd052a11870e4463fdfbfc2581f680edc8d6deb9a401010327200621"
    "5820d04ab232742bb4ab3a1368bd4615e4e6d0224ab71a016baf8520a332c977"
    "8737";
static const char *const MC_RESP_ES =
    "00a363666d74646e6f6e656761747453746d74a0686175746844617461590133"
    "a379a6f6eeafb9a55e378c118034e2751e682fab9f2d30ab13d2125586ce1947"
    "c100000000455350333253332d4649444f3230303100a1463201021111111111"
    "111111111111113cb4e957bc2237584346923325a6c62c5bee66be9b2a5af908"
    "42d69ba894364476ca1cbd7a9780dba2fcbec07e72f3504bc1ae64d8185cdc6a"
    "809a6369dc9c0560c2ae383ea562db74c759a3765617103971f595d684567ba7"
    "e2f1892fa33ee0a100c4552435a5ed2dd8b5cb74d380c8e5b3ae31e66e12c583"
    "d01b74befd052a1198b4615f8a4baf57141bb2967edf06fca501020326200121"
    "58200217e617f0b6443928278f96999e69a23a4f2c152bdf6d6cdf66e5b80282"
    "d4ed225820194a7debcb97712d2dda3ca85aa8765a56f45fc758599652f2897c"
    "65306e5794a16b686d61632d736563726574f5";
static const char *const GA_RESP =
    "00a36861757468446174615825a379a6f6eeafb9a55e378c118034e2751e682f"
    "ab9f2d30ab13d2125586ce19470100000007697369676e61747572655840510d"
    "d3a247a550138cbb4ca47a50f02277c749e02b4e788886a7d1c03d6599931b72"
    "0054974e3389c2dbc93a7284774866b9ccf407d6a1755e56431200ce270b6a63"
    "726564656e7469616ca262696458a1463201031111111111111111111111113d"
    "b4e957bc2237584346923325a6c62c5bee66be9b2a5af90842d69ba894364476"
    "ca1cbd7a9780dba2fcbec07e72f3504bc1ae64d8185cdc6a809a6369dc9c0560"
    "c2ae383ea562db74c759a3765617103971f595d684567ba7e2f1892fa33ee0a1"
    "00c4552435a5ed2dd8b5cb74d380c8e5b3ae31e66e12c583d01b74befd052a11"
    "870e4463fdfbfc2581f680edc8d6deb964747970656a7075626c69632d6b6579";
static const char *const GETKEYAGREEMENT_RESP =
    "00a101a5010203381820012158200217e617f0b6443928278f96999e69a23a4f"
    "2c152bdf6d6cdf66e5b80282d4ed225820194a7debcb97712d2dda3ca85aa876"
    "5a56f45fc758599652f2897c65306e5794";
static const char *const PLAT_PUB =
    "04d65a93977caa3d1b081852ff57a79e465f1660577304baead505dd3a48589c"
    "f350185e895372df6221ea3a137557e473fddb6755f05bd507c3c533fce9c912"
    "85";
static const char *const SHARED_SECRET =
    "98f5bf15dbc72627acd9a8ab61ce21349ea3496d79136adf08ad381cc9c0fa25";
static const char *const SALT_ENC32 =
    "63b04bb6ede244ff8282a175e33176fdd08e3857831ccae3225510cd01dd0177";
static const char *const SALT_AUTH32 =
    "b062323489cb7d8c0db8d4338874804c";
static const char *const SALT_ENC64 =
    "63b04bb6ede244ff8282a175e33176fdd08e3857831ccae3225510cd01dd0177"
    "3d00dd8dba92ef1d8046909ef9151fd95f5e89ecfb5cc519dfc6a29a4781e7e9";
static const char *const SALT_AUTH64 =
    "058698798d2cb606224a5e8fec2baf84";
static const char *const HMAC_OUTPUT32 =
    "a816a633db61d7b8d99126b457b5c426b6cad758b14e46d8ce3036ce42f51199";
static const char *const HMAC_OUTPUT64 =
    "a816a633db61d7b8d99126b457b5c426b6cad758b14e46d8ce3036ce42f51199"
    "034cade2d06ceb5759fea9f6935e31eb50e7d729fe76e297946e6ef141d459e1";
static const char *const HMAC_CIPHERTEXT32 =
    "301b21af9a473864d2e51f4cf70782b1aa323701666fb11480c27e3e2d828871";
static const char *const HMAC_CIPHERTEXT64 =
    "301b21af9a473864d2e51f4cf70782b1aa323701666fb11480c27e3e2d828871"
    "df75fe0770af0e1ae7419bf5e418282aa31ba5cd40d95f4b0f072296128afab4";
static const char *const HMAC_AUTHDATA32 =
    "a379a6f6eeafb9a55e378c118034e2751e682fab9f2d30ab13d2125586ce1947"
    "8100000007a16b686d61632d7365637265745820301b21af9a473864d2e51f4c"
    "f70782b1aa323701666fb11480c27e3e2d828871";
static const char *const HMAC_SIG32 =
    "c29126bdbf9dde78f459c0547f723f47a0fb00ed3a7126aeba669df754ed1cb6"
    "5feb67c7dd542ff660cc946646da0492d1e74ba77d9a5ed6b90611db5e64d003";
static const char *const HMAC_AUTHDATA64 =
    "a379a6f6eeafb9a55e378c118034e2751e682fab9f2d30ab13d2125586ce1947"
    "8100000007a16b686d61632d7365637265745840301b21af9a473864d2e51f4c"
    "f70782b1aa323701666fb11480c27e3e2d828871df75fe0770af0e1ae7419bf5"
    "e418282aa31ba5cd40d95f4b0f072296128afab4";
static const char *const HMAC_SIG64 =
    "9709cf034f6814391c22a55f86eed1215efc1e9b38a1346ad1b6ab560c29016c"
    "45171cd06351ff2063f38b0b33106eea8527aaa378d7cba2f9cc917450502d0b";
static const char *const CRED_HANDLE_RANDOM =
    "463201031111111111111111111111113db4e957bc2237584346923325a6c62c"
    "5bee66be9b2a5af90842d69ba894364476ca1cbd7a9780dba2fcbec07e72f350"
    "4bc1ae64d8185cdc6a809a6369dc9c0560f19d0b0d9651e847f46a9045652423"
    "0a42c6a6e5b7654894d1c2ba1c900dd39222e677061787cf0ffa97e956f1a2ea"
    "c7918c13c44c30e7a1f239569cdf270833b3ce50d53075b004ddd9f3c4046526"
    "bb";
static const char *const CRED_HANDLE_NO_RANDOM_FLAG =
    "463201011111111111111111111111113db4e957bc2237584346923325a6c62c"
    "5bee66be9b2a5af90842d69ba894364476ca1cbd7a9780dba2fcbec07e72f350"
    "4bc1ae64d8185cdc6a809a6369dc9c0560f19d0b0d9651e847f46a9045652423"
    "0a42c6a6e5b7654894d1c2ba1c900dd39222e677061787cf0ffa97e956f1a2ea"
    "c7918c13c44c30e7a1f239569cdf270833c9f6eb7e306f08c8e6f0fe157c83d7"
    "d0";

static void check_getinfo_contract(const uint8_t *resp, uint16_t rlen)
{
    CHECK(resp != NULL && rlen > 1u && resp[0] == FIDO_CTAP2_OK);
    fido_cbor_reader_t r;
    fido_cbor_reader_init(&r, resp + 1u, rlen - 1u);
    size_t pairs = 0u;
    CHECK(fido_cbor_read_map_len(&r, &pairs) == FIDO_CBOR_OK && pairs == 10u);
    bool seen_options = false;
    bool seen_protocols = false;
    for (size_t i = 0; i < pairs; i++) {
        uint64_t key = 0u;
        CHECK(fido_cbor_read_uint(&r, &key) == FIDO_CBOR_OK);
        if (key == 4u) {
            size_t opt_count = 0u;
            CHECK(fido_cbor_read_map_len(&r, &opt_count) == FIDO_CBOR_OK &&
                  opt_count == 4u);
            bool seen_rk = false;
            bool seen_up = false;
            bool seen_uv = false;
            bool seen_plat = false;
            for (size_t j = 0; j < opt_count; j++) {
                const char *name = NULL;
                size_t name_len = 0u;
                bool value = false;
                CHECK(fido_cbor_read_text(&r, &name, &name_len) ==
                      FIDO_CBOR_OK);
                CHECK(fido_cbor_read_bool(&r, &value) == FIDO_CBOR_OK);
                if (same_text(name, name_len, "rk") && !value) {
                    seen_rk = true;
                } else if (same_text(name, name_len, "up") && value) {
                    seen_up = true;
                } else if (same_text(name, name_len, "uv") && !value) {
                    seen_uv = true;
                } else if (same_text(name, name_len, "plat") && !value) {
                    seen_plat = true;
                } else {
                    /* Unknown options (including any clientPin claim) are
                     * not allowed in this contract. */
                    CHECK(false);
                }
            }
            CHECK(seen_rk && seen_up && seen_uv && seen_plat);
            seen_options = true;
        } else if (key == 6u) {
            size_t count = 0u;
            uint64_t proto = 0u;
            CHECK(fido_cbor_read_array_len(&r, &count) == FIDO_CBOR_OK &&
                  count == 1u);
            CHECK(fido_cbor_read_uint(&r, &proto) == FIDO_CBOR_OK &&
                  proto == 1u);
            seen_protocols = true;
        } else if (key == 13u) {
            /* CTAP2.1: key 13 (PIN length metadata) MUST be absent when the
             * clientPin option is absent. */
            CHECK(false);
        } else {
            CHECK(fido_cbor_skip_item(&r, 1u) == FIDO_CBOR_OK);
        }
    }
    CHECK(seen_options && seen_protocols);
    CHECK(fido_cbor_reader_end(&r));
}

static void test_getinfo_and_commands(void)
{
    setup();
    fido_ctap2_ctx_t ctx = make_ctx();
    fido_ctap2_session_t s;
    static const uint8_t cmd_getinfo[] = {0x04, 0xA0};

    fido_ctap2_start_result_t start =
        fido_ctap2_start(&s, &ctx, cmd_getinfo, sizeof(cmd_getinfo));
    CHECK(start == FIDO_CTAP2_START_RESPONSE);
    CHECK(fido_ctap2_response_ready(&s));
    expect_response_hex(&s, GETINFO_RESP);
    check_getinfo_contract(s.response, s.response_len);
    CHECK(fido_cbor_validate(s.response + 1u, s.response_len - 1u) ==
          FIDO_CBOR_OK);
    CHECK(fido_ctap2_session_action(&s) == FIDO_CTAP2_ACTION_NONE);

    /* getInfo works when disabled or storage is unavailable. */
    ctx.enabled = false;
    ctx.storage_ok = false;
    start = fido_ctap2_start(&s, &ctx, cmd_getinfo, sizeof(cmd_getinfo));
    CHECK(start == FIDO_CTAP2_START_RESPONSE);
    expect_response_hex(&s, GETINFO_RESP);
    check_getinfo_contract(s.response, s.response_len);

    /* CBOR tags are rejected by the strict CTAP2 subset. */
    static const uint8_t gi_tag[] = {0x04, 0xC0, 0x00};
    start = fido_ctap2_start(&s, &ctx, gi_tag, sizeof(gi_tag));
    expect_status(&s, s.response_len, FIDO_CTAP2_ERR_INVALID_CBOR);

    /* Non-empty getInfo params map rejected; non-map is type error. */
    static const uint8_t gi_bad_map[] = {0x04, 0xA1, 0x00, 0x00};
    static const uint8_t gi_arr[] = {0x04, 0x80};
    start = fido_ctap2_start(&s, &ctx, gi_bad_map, sizeof(gi_bad_map));
    CHECK(start == FIDO_CTAP2_START_RESPONSE);
    expect_status(&s, s.response_len, FIDO_CTAP2_ERR_INVALID_CBOR);
    start = fido_ctap2_start(&s, &ctx, gi_arr, sizeof(gi_arr));
    CHECK(start == FIDO_CTAP2_START_RESPONSE);
    expect_status(&s, s.response_len, FIDO_CTAP2_ERR_CBOR_UNEXPECTED_TYPE);

    /* Unsupported commands and getNextAssertion statuses. */
    static const struct {
        uint8_t cmd;
        uint8_t status;
    } cmds[] = {
        {0x03, FIDO_CTAP2_ERR_NOT_ALLOWED},
        {0x08, FIDO_CTAP2_ERR_NOT_ALLOWED},
        {0x09, FIDO_CTAP2_ERR_INVALID_COMMAND},
        {0x0A, FIDO_CTAP2_ERR_INVALID_COMMAND},
        {0x0B, FIDO_CTAP2_ERR_INVALID_COMMAND},
        {0x0C, FIDO_CTAP2_ERR_INVALID_COMMAND},
        {0x0D, FIDO_CTAP2_ERR_INVALID_COMMAND},
        {0x55, FIDO_CTAP2_ERR_INVALID_COMMAND},
    };
    for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++) {
        uint8_t req[2] = {cmds[i].cmd, 0xA0};
        start = fido_ctap2_start(&s, &ctx, req, sizeof(req));
        CHECK(start == FIDO_CTAP2_START_RESPONSE);
        expect_status(&s, s.response_len, cmds[i].status);
    }

    /* Truncated/empty/oversized/malformed requests. */
    uint8_t one[1] = {0x04};
    start = fido_ctap2_start(&s, &ctx, one, 1u);
    expect_status(&s, s.response_len, FIDO_CTAP2_ERR_INVALID_CBOR);
    start = fido_ctap2_start(&s, &ctx, one, 0u);
    expect_status(&s, s.response_len, FIDO_CTAP2_ERR_INVALID_LENGTH);
    start = fido_ctap2_start(&s, &ctx, NULL, 4u);
    expect_status(&s, s.response_len, FIDO_CTAP2_ERR_INVALID_LENGTH);
    uint8_t big[FIDO_CTAP2_MAX_REQUEST + 1];
    memset(big, 0, sizeof(big));
    big[0] = 0x04;
    start = fido_ctap2_start(&s, &ctx, big, sizeof(big));
    expect_status(&s, s.response_len, FIDO_CTAP2_ERR_REQUEST_TOO_LARGE);
    static const uint8_t bad_cbor[] = {0x04, 0x18, 0x17};
    start = fido_ctap2_start(&s, &ctx, bad_cbor, sizeof(bad_cbor));
    expect_status(&s, s.response_len, FIDO_CTAP2_ERR_INVALID_CBOR);
    fido_ctap2_session_zeroize(&s);
}

static void test_clientpin_and_key_agreement(void)
{
    setup();
    fido_ctap2_ctx_t ctx = make_ctx();
    fido_ctap2_session_t s;
    obuf req;

    /* getKeyAgreement needs no UP and returns a stable per-boot P-256 key. */
    build_clientpin(&req, 1, 1u, FIDO_CTAP2_CLIENTPIN_SUBCMD_GET_KEY_AGREEMENT);
    fido_ctap2_start_result_t start =
        fido_ctap2_start(&s, &ctx, req.b, req.n);
    CHECK(start == FIDO_CTAP2_START_RESPONSE);
    CHECK(fido_ctap2_response_ready(&s));
    expect_response_hex(&s, GETKEYAGREEMENT_RESP);
    CHECK(fido_cbor_validate(s.response + 1u, s.response_len - 1u) ==
          FIDO_CBOR_OK);
    CHECK(g_key_agreement.ready);
    CHECK(fido_ctap2_session_action(&s) == FIDO_CTAP2_ACTION_NONE);
    uint16_t first_len = s.response_len;
    uint8_t first_resp[FIDO_CTAP2_MAX_RESPONSE];
    memcpy(first_resp, s.response, first_len);

    /* Repeated calls and absent pinUvAuthProtocol (default 1) are stable. */
    build_clientpin(&req, 0, 0u, FIDO_CTAP2_CLIENTPIN_SUBCMD_GET_KEY_AGREEMENT);
    start = fido_ctap2_start(&s, &ctx, req.b, req.n);
    CHECK(start == FIDO_CTAP2_START_RESPONSE);
    CHECK(s.response_len == first_len &&
          memcmp(s.response, first_resp, first_len) == 0);

    /* Available while disabled or storage-failed; no PIN state involved. */
    ctx.enabled = false;
    ctx.storage_ok = false;
    start = fido_ctap2_start(&s, &ctx, req.b, req.n);
    CHECK(start == FIDO_CTAP2_START_RESPONSE);
    CHECK(s.response_len == first_len &&
          memcmp(s.response, first_resp, first_len) == 0);
    ctx.enabled = true;
    ctx.storage_ok = true;

    /* Protocol 2 is unsupported for getKeyAgreement. */
    build_clientpin(&req, 1, 2u, FIDO_CTAP2_CLIENTPIN_SUBCMD_GET_KEY_AGREEMENT);
    start = fido_ctap2_start(&s, &ctx, req.b, req.n);
    CHECK(start == FIDO_CTAP2_START_RESPONSE);
    expect_status(&s, s.response_len, FIDO_CTAP2_ERR_INVALID_PARAMETER);

    /* Every other clientPIN subcommand is INVALID_SUBCOMMAND (no PIN state,
     * lockout or token is ever created). */
    const uint64_t unsupported[] = {0x01u, 0x03u, 0x04u, 0x05u,
                                    0x06u, 0x07u, 0x09u, 0xFFu};
    for (size_t i = 0; i < sizeof(unsupported) / sizeof(unsupported[0]); i++) {
        build_clientpin(&req, 1, 1u, unsupported[i]);
        start = fido_ctap2_start(&s, &ctx, req.b, req.n);
        CHECK(start == FIDO_CTAP2_START_RESPONSE);
        expect_status(&s, s.response_len,
                      FIDO_CTAP2_ERR_INVALID_SUBCOMMAND);
    }
    build_clientpin(&req, 0, 0u, FIDO_CTAP2_CLIENTPIN_SUBCMD_GET_KEY_AGREEMENT);
    start = fido_ctap2_start(&s, &ctx, req.b, req.n);
    CHECK(start == FIDO_CTAP2_START_RESPONSE);
    CHECK(s.response_len == first_len &&
          memcmp(s.response, first_resp, first_len) == 0);

    /* Missing subcommand, wrong protocol type, non-map and malformed CBOR. */
    obuf raw;
    memset(&raw, 0, sizeof(raw));
    o_uint(&raw, FIDO_CTAP2_CMD_CLIENT_PIN);
    o_map(&raw, 1u);
    o_uint(&raw, 1u);
    o_uint(&raw, 1u);
    start = fido_ctap2_start(&s, &ctx, raw.b, raw.n);
    CHECK(start == FIDO_CTAP2_START_RESPONSE);
    expect_status(&s, s.response_len, FIDO_CTAP2_ERR_MISSING_PARAMETER);

    memset(&raw, 0, sizeof(raw));
    o_uint(&raw, FIDO_CTAP2_CMD_CLIENT_PIN);
    o_map(&raw, 2u);
    o_uint(&raw, 1u);
    o_text(&raw, "v1");
    o_uint(&raw, 2u);
    o_uint(&raw, FIDO_CTAP2_CLIENTPIN_SUBCMD_GET_KEY_AGREEMENT);
    start = fido_ctap2_start(&s, &ctx, raw.b, raw.n);
    CHECK(start == FIDO_CTAP2_START_RESPONSE);
    expect_status(&s, s.response_len,
                  FIDO_CTAP2_ERR_CBOR_UNEXPECTED_TYPE);

    static const uint8_t cp_arr[] = {FIDO_CTAP2_CMD_CLIENT_PIN, 0x80};
    start = fido_ctap2_start(&s, &ctx, cp_arr, sizeof(cp_arr));
    CHECK(start == FIDO_CTAP2_START_RESPONSE);
    expect_status(&s, s.response_len,
                  FIDO_CTAP2_ERR_CBOR_UNEXPECTED_TYPE);
    static const uint8_t cp_bad[] = {FIDO_CTAP2_CMD_CLIENT_PIN, 0x18, 0x17};
    start = fido_ctap2_start(&s, &ctx, cp_bad, sizeof(cp_bad));
    CHECK(start == FIDO_CTAP2_START_RESPONSE);
    expect_status(&s, s.response_len, FIDO_CTAP2_ERR_INVALID_CBOR);
    fido_ctap2_session_zeroize(&s);
}

static void test_makecredential_eddsa_vectors(void)
{
    setup();
    fido_ctap2_ctx_t ctx = make_ctx();
    fido_ctap2_session_t s;
    obuf req;
    int64_t algs[1] = {FIDO_CTAP2_ALG_EDDSA};

    build_mc(&req, "example.com", algs, 1u, 1, NULL, 0u);
    fido_ctap2_start_result_t start =
        fido_ctap2_start(&s, &ctx, req.b, req.n);
    CHECK(start == FIDO_CTAP2_START_NEED_PRESENCE);
    CHECK(s.action == FIDO_CTAP2_ACTION_MAKE_CREDENTIAL);
    CHECK(fido_ctap2_session_action(&s) ==
          FIDO_CTAP2_ACTION_MAKE_CREDENTIAL);
    CHECK(fido_ctap2_session_rp_hash(&s) != NULL);
    CHECK(!fido_ctap2_response_ready(&s));
    CHECK(fido_ctap2_confirm(&s, FIDO_CTAP2_UP_CONFIRMED) == FIDO_OK);
    CHECK(fido_ctap2_response_ready(&s));
    expect_response_hex(&s, MC_RESP);

    /* Without hmac-secret: response lacks ED/extension, but the credential
     * still stores both CredRandom values (flags bit1 set) so a later
     * GetAssertion hmac-secret request can produce output. */
    build_mc(&req, "example.com", algs, 1u, 0, NULL, 0u);
    start = fido_ctap2_start(&s, &ctx, req.b, req.n);
    CHECK(start == FIDO_CTAP2_START_NEED_PRESENCE);
    CHECK(fido_ctap2_confirm(&s, FIDO_CTAP2_UP_CONFIRMED) == FIDO_OK);
    expect_response_hex(&s, MC_RESP_NOHMAC);
    uint16_t alen = 0u;
    const uint8_t *resp = fido_ctap2_session_response(&s, &alen);
    const uint8_t *ad = NULL;
    size_t adlen = 0u;
    CHECK(response_bytes(resp, alen, "authData", &ad, &adlen) == 0);
    uint8_t want_handle[FIDO_CTAP2_CRED_ID_SIZE];
    CHECK(hex_decode(ED_HANDLE_HMAC, want_handle, sizeof(want_handle)) ==
          FIDO_CTAP2_CRED_ID_SIZE);
    CHECK(adlen == 55u + FIDO_CTAP2_CRED_ID_SIZE + 42u);
    CHECK(memcmp(ad + 55u, want_handle, FIDO_CTAP2_CRED_ID_SIZE) == 0);
    CHECK(ad[32] == 0x41u); /* UP | AT, no ED; UV bit (0x04) stays clear */
    CHECK((ad[32] & 0x04u) == 0u);
    CHECK((want_handle[3] & FIDO_CTAP2_CRED_FLAG_HMAC_SECRET) != 0u);

    /* Two independent random values are generated and stored. */
    setup();
    g_rng_sequence = true;
    g_rng_seq_calls = 0u;
    ctx = make_ctx();
    build_mc(&req, "example.com", algs, 1u, 1, NULL, 0u);
    start = fido_ctap2_start(&s, &ctx, req.b, req.n);
    CHECK(start == FIDO_CTAP2_START_NEED_PRESENCE);
    CHECK(fido_ctap2_confirm(&s, FIDO_CTAP2_UP_CONFIRMED) == FIDO_OK);
    CHECK(g_rng_seq_calls == 4u); /* key, WithUV, WithoutUV, nonce */
    resp = fido_ctap2_session_response(&s, &alen);
    ad = NULL;
    adlen = 0u;
    CHECK(response_bytes(resp, alen, "authData", &ad, &adlen) == 0);
    uint8_t handle[FIDO_CTAP2_CRED_ID_SIZE];
    CHECK(adlen >= 55u + FIDO_CTAP2_CRED_ID_SIZE);
    memcpy(handle, ad + 55u, sizeof(handle));
    uint8_t rp_hash[32];
    CHECK(fido_sha256((const uint8_t *)"example.com", 11u, rp_hash) ==
          FIDO_OK);
    fido_ctap2_cred_t cred;
    CHECK(fido_ctap2_cred_unwrap(g_master, rp_hash, handle, sizeof(handle),
                                 &cred) == FIDO_OK);
    uint8_t want_uv[32];
    uint8_t want_no_uv[32];
    memset(want_uv, 0x21, sizeof(want_uv));
    memset(want_no_uv, 0x31, sizeof(want_no_uv));
    CHECK(cred.hmac_enabled);
    CHECK(memcmp(cred.cred_random_with_uv, want_uv, 32u) == 0);
    CHECK(memcmp(cred.cred_random_without_uv, want_no_uv, 32u) == 0);
    CHECK(memcmp(cred.cred_random_with_uv, cred.cred_random_without_uv,
                 32u) != 0);
    fido_ctap2_cred_zeroize(&cred);
    fido_ctap2_session_zeroize(&s);
}

static void test_makecredential_es256(void)
{
    setup();
    fido_ctap2_ctx_t ctx = make_ctx();
    fido_ctap2_session_t s;
    obuf req;
    int64_t algs[2] = {FIDO_CTAP2_ALG_EDDSA, FIDO_CTAP2_ALG_ES256};
    /* ES256 is second in the list; engine picks the first supported. */
    build_mc(&req, "example.com", algs, 2u, 1, NULL, 0u);
    fido_ctap2_start_result_t start =
        fido_ctap2_start(&s, &ctx, req.b, req.n);
    CHECK(start == FIDO_CTAP2_START_NEED_PRESENCE);
    CHECK(fido_ctap2_confirm(&s, FIDO_CTAP2_UP_CONFIRMED) == FIDO_OK);
    uint16_t rlen = 0u;
    const uint8_t *resp = fido_ctap2_session_response(&s, &rlen);
    const uint8_t *ad = NULL;
    size_t adlen = 0u;
    CHECK(response_bytes(resp, rlen, "authData", &ad, &adlen) == 0);
    uint8_t want_handle[FIDO_CTAP2_CRED_ID_SIZE];
    CHECK(hex_decode(ED_HANDLE_HMAC, want_handle, sizeof(want_handle)) ==
          FIDO_CTAP2_CRED_ID_SIZE);
    CHECK(memcmp(ad + 55u, want_handle, FIDO_CTAP2_CRED_ID_SIZE) == 0);

    /* Request only ES256. */
    int64_t es[1] = {FIDO_CTAP2_ALG_ES256};
    build_mc(&req, "example.com", es, 1u, 1, NULL, 0u);
    start = fido_ctap2_start(&s, &ctx, req.b, req.n);
    CHECK(start == FIDO_CTAP2_START_NEED_PRESENCE);
    CHECK(fido_ctap2_confirm(&s, FIDO_CTAP2_UP_CONFIRMED) == FIDO_OK);
    expect_response_hex(&s, MC_RESP_ES);
    resp = fido_ctap2_session_response(&s, &rlen);
    ad = NULL;
    adlen = 0u;
    CHECK(response_bytes(resp, rlen, "authData", &ad, &adlen) == 0);
    CHECK(hex_decode(ES_HANDLE_HMAC, want_handle, sizeof(want_handle)) ==
          FIDO_CTAP2_CRED_ID_SIZE);
    uint8_t want_cose[128];
    size_t cose_len = hex_decode(COSE_ES, want_cose, sizeof(want_cose));
    const size_t cose_off = 55u + FIDO_CTAP2_CRED_ID_SIZE;
    CHECK(cose_len > 0u && adlen == cose_off + cose_len + 14u);
    CHECK(memcmp(ad + cose_off, want_cose, cose_len) == 0);
    CHECK(memcmp(ad + 55u, want_handle, FIDO_CTAP2_CRED_ID_SIZE) == 0);
    fido_ctap2_session_zeroize(&s);
}

static void test_getassertion_eddsa_and_counter(void)
{
    setup();
    fido_ctap2_ctx_t ctx = make_ctx();
    fido_ctap2_session_t s;
    obuf req;
    uint8_t handle[FIDO_CTAP2_CRED_ID_SIZE];
    CHECK(hex_decode(ED_HANDLE_HMAC, handle, sizeof(handle)) ==
          FIDO_CTAP2_CRED_ID_SIZE);

    build_ga(&req, "example.com", handle, sizeof(handle), 0, NULL, 0u);
    fido_ctap2_start_result_t start =
        fido_ctap2_start(&s, &ctx, req.b, req.n);
    CHECK(start == FIDO_CTAP2_START_NEED_PRESENCE);
    CHECK(s.action == FIDO_CTAP2_ACTION_GET_ASSERTION);
    CHECK(g_counter_calls == 0); /* counter only after UP confirmation */
    CHECK(fido_ctap2_confirm(&s, FIDO_CTAP2_UP_CONFIRMED) == FIDO_OK);
    CHECK(g_counter_calls == 1);
    CHECK(g_counter_value == 8u);
    expect_response_hex(&s, GA_RESP);
    fido_ctap2_session_zeroize(&s);

    /* Wrong RP, tampered handle, empty/no allowList => NO_CREDENTIALS. */
    build_ga(&req, "other.example", handle, sizeof(handle), 0, NULL, 0u);
    start = fido_ctap2_start(&s, &ctx, req.b, req.n);
    CHECK(start == FIDO_CTAP2_START_RESPONSE);
    expect_status(&s, s.response_len, FIDO_CTAP2_ERR_NO_CREDENTIALS);
    build_ga(&req, "other.example", handle, sizeof(handle), 0, NULL, 0u);
    /* Fix request RP to example.com but tamper handle. */
    build_ga(&req, "example.com", handle, sizeof(handle), 0, NULL, 0u);
    for (size_t i = 0; i < req.n; i++) {
        if (req.b[i] == 0x46u && i + 2u < req.n &&
            req.b[i + 1u] == 0x32u) {
            req.b[i + 2u] ^= 0x01u;
            break;
        }
    }
    start = fido_ctap2_start(&s, &ctx, req.b, req.n);
    CHECK(start == FIDO_CTAP2_START_RESPONSE);
    expect_status(&s, s.response_len, FIDO_CTAP2_ERR_NO_CREDENTIALS);
    build_ga(&req, "example.com", NULL, 0u, 0, NULL, 0u);
    start = fido_ctap2_start(&s, &ctx, req.b, req.n);
    expect_status(&s, s.response_len, FIDO_CTAP2_ERR_NO_CREDENTIALS);
    build_ga(&req, "example.com", NULL, 0u, 1, NULL, 0u);
    start = fido_ctap2_start(&s, &ctx, req.b, req.n);
    expect_status(&s, s.response_len, FIDO_CTAP2_ERR_NO_CREDENTIALS);
    fido_ctap2_session_zeroize(&s);
}

static void test_getassertion_es256(void)
{
    setup();
    fido_ctap2_ctx_t ctx = make_ctx();
    fido_ctap2_session_t s;
    obuf req;
    uint8_t handle[FIDO_CTAP2_CRED_ID_SIZE];
    CHECK(hex_decode(ES_HANDLE_HMAC, handle, sizeof(handle)) == FIDO_CTAP2_CRED_ID_SIZE);
    build_ga(&req, "example.com", handle, sizeof(handle), 0, NULL, 0u);
    fido_ctap2_start_result_t start =
        fido_ctap2_start(&s, &ctx, req.b, req.n);
    CHECK(start == FIDO_CTAP2_START_NEED_PRESENCE);
    CHECK(fido_ctap2_confirm(&s, FIDO_CTAP2_UP_CONFIRMED) == FIDO_OK);
    uint16_t rlen = 0u;
    const uint8_t *resp = fido_ctap2_session_response(&s, &rlen);
    const uint8_t *ad = NULL;
    const uint8_t *sig = NULL;
    size_t adlen = 0u;
    size_t siglen = 0u;
    CHECK(response_bytes(resp, rlen, "authData", &ad, &adlen) == 0);
    CHECK(response_bytes(resp, rlen, "signature", &sig, &siglen) == 0);
    CHECK(adlen == 37u);
    CHECK(ad[32] == 0x01u);
    uint32_t ctr = ((uint32_t)ad[33] << 24) | ((uint32_t)ad[34] << 16) |
                   ((uint32_t)ad[35] << 8) | ad[36];
    CHECK(ctr == 7u);
    uint8_t tbs[37u + 32u];
    memcpy(tbs, ad, adlen);
    memcpy(tbs + adlen, CDH, 32u);
    uint8_t digest[32];
    CHECK(fido_sha256(tbs, sizeof(tbs), digest) == FIDO_OK);
    uint8_t pub[65];
    CHECK(hex_decode(ES_PUB, pub, sizeof(pub)) == 65u);
    CHECK(fido_ecdsa_verify_digest(pub, digest, sig, siglen) == FIDO_OK);
    fido_ctap2_session_zeroize(&s);
}

static int mc_extract_handle(const uint8_t *resp, uint16_t rlen,
                             uint8_t handle[FIDO_CTAP2_CRED_ID_SIZE])
{
    const uint8_t *ad = NULL;
    size_t adlen = 0u;
    if (response_bytes(resp, rlen, "authData", &ad, &adlen) != 0 ||
        adlen < 55u + FIDO_CTAP2_CRED_ID_SIZE) {
        return -1;
    }
    size_t id_len = ((size_t)ad[53] << 8) | ad[54];
    if (id_len != FIDO_CTAP2_CRED_ID_SIZE ||
        adlen < 55u + id_len) {
        return -1;
    }
    memcpy(handle, ad + 55u, id_len);
    return 0;
}

static int ad_hmac_extension_output(const uint8_t *ad, size_t adlen,
                                    const uint8_t **ct, size_t *ctlen)
{
    if (ad == NULL || ct == NULL || ctlen == NULL || adlen < 37u ||
        (ad[32] & 0x80u) == 0u) {
        return -1;
    }
    if (fido_cbor_validate(ad + 37u, adlen - 37u) != FIDO_CBOR_OK) {
        return -1;
    }
    fido_cbor_reader_t r;
    fido_cbor_reader_init(&r, ad + 37u, adlen - 37u);
    size_t n = 0u;
    if (fido_cbor_read_map_len(&r, &n) != FIDO_CBOR_OK || n != 1u) {
        return -1;
    }
    const char *key = NULL;
    size_t key_len = 0u;
    if (fido_cbor_read_text(&r, &key, &key_len) != FIDO_CBOR_OK ||
        key_len != 11u || memcmp(key, "hmac-secret", 11u) != 0) {
        return -1;
    }
    if (fido_cbor_read_bytes(&r, ct, ctlen) != FIDO_CBOR_OK) {
        return -1;
    }
    if (*ctlen != 32u && *ctlen != 64u) {
        return -1;
    }
    return 0;
}

static void parse_hmac_response(const uint8_t *resp, uint16_t rlen,
                                const char *want_ad_hex,
                                const char *want_sig_hex)
{
    const uint8_t *ad = NULL;
    const uint8_t *sig = NULL;
    size_t adlen = 0u;
    size_t siglen = 0u;
    CHECK(response_bytes(resp, rlen, "authData", &ad, &adlen) == 0);
    CHECK(response_bytes(resp, rlen, "signature", &sig, &siglen) == 0);
    if (ad != NULL) {
        expect_hex(ad, adlen, want_ad_hex);
    }
    if (sig != NULL) {
        expect_hex(sig, siglen, want_sig_hex);
    }
}

static void test_hmac_secret_vectors(void)
{
    const struct {
        const char *ext_hex;
        const char *want_ad;
        const char *want_sig;
        const char *want_ct;
        const char *want_output;
        int salt_len;
    } cases[] = {
        {NULL, HMAC_AUTHDATA32, HMAC_SIG32, HMAC_CIPHERTEXT32,
         HMAC_OUTPUT32, 32},
        {NULL, HMAC_AUTHDATA64, HMAC_SIG64, HMAC_CIPHERTEXT64,
         HMAC_OUTPUT64, 64},
    };
    for (size_t i = 0; i < 2u; i++) {
        setup();
        fido_ctap2_ctx_t ctx = make_ctx();
        fido_ctap2_session_t s;
        obuf req;
        obuf ext;
        obuf cp;
        uint8_t handle[FIDO_CTAP2_CRED_ID_SIZE];
        uint8_t plat_pub[65];
        uint8_t salt_enc[64];
        uint8_t salt_auth[16];
        CHECK(hex_decode(PLAT_PUB, plat_pub, sizeof(plat_pub)) == 65u);
        size_t enc_len = hex_decode(
            i == 0 ? SALT_ENC32 : SALT_ENC64, salt_enc, sizeof(salt_enc));
        size_t auth_len = hex_decode(
            i == 0 ? SALT_AUTH32 : SALT_AUTH64, salt_auth, sizeof(salt_auth));
        CHECK(enc_len == (size_t)cases[i].salt_len);
        CHECK(auth_len == 16u);
        /* Protocol v1 key agreement prerequisite. */
        build_clientpin(&cp, 1, 1u,
                        FIDO_CTAP2_CLIENTPIN_SUBCMD_GET_KEY_AGREEMENT);
        CHECK(fido_ctap2_start(&s, &ctx, cp.b, cp.n) ==
              FIDO_CTAP2_START_RESPONSE);
        expect_response_hex(&s, GETKEYAGREEMENT_RESP);
        /* Test explicit pinUvAuthProtocol=1 for 32-byte salts and omitted
         * (default 1) for 64-byte salts. */
        memset(&ext, 0, sizeof(ext));
        o_hmac_ext(&ext, plat_pub, salt_enc, enc_len, salt_auth, auth_len,
                   i == 0 ? 1 : 0, 1u);
        CHECK(hex_decode(ED_HANDLE_HMAC, handle, sizeof(handle)) ==
              FIDO_CTAP2_CRED_ID_SIZE);
        build_ga(&req, "example.com", handle, sizeof(handle), 0, ext.b,
                 ext.n);
        fido_ctap2_start_result_t start =
            fido_ctap2_start(&s, &ctx, req.b, req.n);
        CHECK(start == FIDO_CTAP2_START_NEED_PRESENCE);
        CHECK(fido_ctap2_confirm(&s, FIDO_CTAP2_UP_CONFIRMED) == FIDO_OK);
        uint16_t rlen = 0u;
        const uint8_t *resp = fido_ctap2_session_response(&s, &rlen);
        parse_hmac_response(resp, rlen, cases[i].want_ad, cases[i].want_sig);

        /* Response extension is the raw ciphertext byte string directly. */
        const uint8_t *ad = NULL;
        const uint8_t *ct = NULL;
        size_t adlen = 0u;
        size_t ctlen = 0u;
        CHECK(response_bytes(resp, rlen, "authData", &ad, &adlen) == 0);
        CHECK(ad_hmac_extension_output(ad, adlen, &ct, &ctlen) == 0);
        if (ct != NULL) {
            expect_hex(ct, ctlen, cases[i].want_ct);
            uint8_t shared[32];
            uint8_t zero_iv[16];
            uint8_t ct_copy[64];
            uint8_t decrypt[64];
            uint8_t tampered_pre[64];
            memset(zero_iv, 0, sizeof(zero_iv));
            CHECK(hex_decode(SHARED_SECRET, shared, sizeof(shared)) == 32u);
            memcpy(ct_copy, ct, ctlen);
            memcpy(tampered_pre, ct, ctlen);
            CHECK(fido_ctap2_aes256_cbc_decrypt(shared, zero_iv, ct_copy,
                                                ctlen, decrypt) == FIDO_OK);
            expect_hex(decrypt, ctlen, cases[i].want_output);
            tampered_pre[0] ^= 0x01u;
            CHECK(fido_ctap2_aes256_cbc_decrypt(shared, zero_iv,
                                                tampered_pre, ctlen,
                                                ct_copy) == FIDO_OK);
            CHECK(memcmp(ct_copy, decrypt, ctlen) != 0);
            fido_zeroize(shared, sizeof(shared));
            fido_zeroize(decrypt, sizeof(decrypt));
        }
        fido_ctap2_session_zeroize(&s);
    }

    /* Credential created without requesting hmac-secret still has both
     * CredRandoms (spec SHOULD), so GetAssertion must return output instead
     * of rejecting the request. */
    setup();
    fido_ctap2_ctx_t ctx = make_ctx();
    fido_ctap2_session_t s;
    obuf req;
    obuf ext;
    int64_t ed[1] = {FIDO_CTAP2_ALG_EDDSA};
    uint8_t handle[FIDO_CTAP2_CRED_ID_SIZE];
    uint8_t plat_pub[65];
    uint8_t salt_enc[64];
    uint8_t salt_auth[16];
    build_mc(&req, "example.com", ed, 1u, 0, NULL, 0u);
    CHECK(fido_ctap2_start(&s, &ctx, req.b, req.n) ==
          FIDO_CTAP2_START_NEED_PRESENCE);
    CHECK(fido_ctap2_confirm(&s, FIDO_CTAP2_UP_CONFIRMED) == FIDO_OK);
    uint16_t rlen = 0u;
    const uint8_t *resp = fido_ctap2_session_response(&s, &rlen);
    CHECK(mc_extract_handle(resp, rlen, handle) == 0);
    CHECK(hex_decode(PLAT_PUB, plat_pub, sizeof(plat_pub)) == 65u);
    size_t enc_len = hex_decode(SALT_ENC32, salt_enc, sizeof(salt_enc));
    size_t auth_len = hex_decode(SALT_AUTH32, salt_auth, sizeof(salt_auth));
    memset(&ext, 0, sizeof(ext));
    o_hmac_ext(&ext, plat_pub, salt_enc, enc_len, salt_auth, auth_len, 0, 0u);
    build_ga(&req, "example.com", handle, sizeof(handle), 0, ext.b, ext.n);
    CHECK(fido_ctap2_start(&s, &ctx, req.b, req.n) ==
          FIDO_CTAP2_START_NEED_PRESENCE);
    CHECK(fido_ctap2_confirm(&s, FIDO_CTAP2_UP_CONFIRMED) == FIDO_OK);
    resp = fido_ctap2_session_response(&s, &rlen);
    parse_hmac_response(resp, rlen, HMAC_AUTHDATA32, HMAC_SIG32);
    fido_ctap2_session_zeroize(&s);

    /* Credential with flags bit1 clear lacks CredRandom: extension is ignored
     * (no output, no ED flag), assertion still succeeds. */
    setup();
    ctx = make_ctx();
    CHECK(hex_decode(CRED_HANDLE_NO_RANDOM_FLAG, handle, sizeof(handle)) ==
          FIDO_CTAP2_CRED_ID_SIZE);
    memset(&ext, 0, sizeof(ext));
    o_hmac_ext(&ext, plat_pub, salt_enc, enc_len, salt_auth, auth_len, 0, 0u);
    build_ga(&req, "example.com", handle, sizeof(handle), 0, ext.b, ext.n);
    CHECK(fido_ctap2_start(&s, &ctx, req.b, req.n) ==
          FIDO_CTAP2_START_NEED_PRESENCE);
    CHECK(fido_ctap2_confirm(&s, FIDO_CTAP2_UP_CONFIRMED) == FIDO_OK);
    rlen = 0u;
    resp = fido_ctap2_session_response(&s, &rlen);
    const uint8_t *ad = NULL;
    size_t adlen = 0u;
    CHECK(response_bytes(resp, rlen, "authData", &ad, &adlen) == 0);
    CHECK(ad != NULL && adlen == 37u && ad[32] == 0x01u);
    fido_ctap2_session_zeroize(&s);
}

static void test_hmac_secret_errors(void)
{
    uint8_t plat_pub[65];
    uint8_t salt_enc[64];
    uint8_t salt_auth[16];
    uint8_t handle[FIDO_CTAP2_CRED_ID_SIZE];
    CHECK(hex_decode(PLAT_PUB, plat_pub, sizeof(plat_pub)) == 65u);
    size_t enc_len = hex_decode(SALT_ENC32, salt_enc, sizeof(salt_enc));
    size_t auth_len = hex_decode(SALT_AUTH32, salt_auth, sizeof(salt_auth));
    CHECK(hex_decode(ED_HANDLE_HMAC, handle, sizeof(handle)) ==
          FIDO_CTAP2_CRED_ID_SIZE);

    struct {
        int mode;
        uint8_t want;
    } errs[] = {
        {0, FIDO_CTAP2_ERR_PIN_AUTH_INVALID}, /* bad saltAuth */
        {1, FIDO_CTAP2_ERR_INVALID_PARAMETER}, /* bad kty */
        {2, FIDO_CTAP2_ERR_INVALID_PARAMETER}, /* bad alg */
        {3, FIDO_CTAP2_ERR_INVALID_PARAMETER}, /* bad crv */
        {4, FIDO_CTAP2_ERR_INVALID_PARAMETER}, /* x wrong length */
        {5, FIDO_CTAP2_ERR_INVALID_PARAMETER}, /* point off curve */
        {6, FIDO_CTAP2_ERR_PIN_AUTH_INVALID}, /* protocol 2 unsupported */
        {7, FIDO_CTAP2_ERR_INVALID_PARAMETER}, /* authenticated saltEnc 16 */
        {8, FIDO_CTAP2_ERR_INVALID_PARAMETER}, /* authenticated saltEnc 48 */
        {9, FIDO_CTAP2_ERR_CBOR_UNEXPECTED_TYPE}, /* saltAuth wrong type */
        {10, FIDO_CTAP2_ERR_PIN_AUTH_INVALID}, /* saltAuth length 15 */
        {11, FIDO_CTAP2_ERR_MISSING_PARAMETER}, /* missing keyAgreement */
        {12, FIDO_CTAP2_ERR_MISSING_PARAMETER}, /* missing saltEnc */
        {13, FIDO_CTAP2_ERR_MISSING_PARAMETER}, /* missing saltAuth */
        {14, FIDO_CTAP2_ERR_PIN_AUTH_INVALID}, /* bad saltAuth + len 16 */
        {15, FIDO_CTAP2_ERR_INVALID_PARAMETER}, /* authenticated len 17 */
    };
    for (size_t i = 0; i < sizeof(errs) / sizeof(errs[0]); i++) {
        setup();
        fido_ctap2_ctx_t ctx = make_ctx();
        fido_ctap2_session_t s;
        obuf req;
        obuf ext;
        memset(&ext, 0, sizeof(ext));
        uint8_t bad_auth[16];
        memcpy(bad_auth, salt_auth, sizeof(bad_auth));
        if (errs[i].mode == 0) {
            bad_auth[0] ^= 0x01u;
            o_hmac_ext(&ext, plat_pub, salt_enc, enc_len, bad_auth,
                       auth_len, 0, 0u);
        } else if (errs[i].mode >= 1 && errs[i].mode <= 5) {
            int64_t kty = 2;
            int64_t alg = -25;
            int64_t crv = 1;
            const uint8_t *x = plat_pub + 1u;
            size_t xlen = 32u;
            const uint8_t *y = plat_pub + 33u;
            size_t ylen = 32u;
            uint8_t xcopy[32];
            uint8_t ycopy[32];
            memcpy(xcopy, plat_pub + 1u, 32u);
            memcpy(ycopy, plat_pub + 33u, 32u);
            if (errs[i].mode == 1) {
                kty = 3;
            } else if (errs[i].mode == 2) {
                alg = -7;
            } else if (errs[i].mode == 3) {
                crv = 2;
            } else if (errs[i].mode == 4) {
                x = xcopy;
                xlen = 31u;
            } else if (errs[i].mode == 5) {
                ycopy[31] ^= 0x01u;
                x = xcopy;
                y = ycopy;
            }
            o_hmac_ext_bad_cose(&ext, kty, alg, crv, x, xlen, y, ylen,
                                salt_enc, enc_len, salt_auth, auth_len);
        } else if (errs[i].mode == 6) {
            o_hmac_ext(&ext, plat_pub, salt_enc, enc_len, salt_auth,
                       auth_len, 1, 2u);
        } else if (errs[i].mode == 7 || errs[i].mode == 8 ||
                   errs[i].mode == 14 || errs[i].mode == 15) {
            uint8_t se[48];
            uint8_t sa[16];
            size_t se_len = 0u;
            memset(se, 0x11, sizeof(se));
            memset(sa, 0x22, sizeof(sa));
            if (errs[i].mode == 7 || errs[i].mode == 14) {
                se_len = 16u;
                if (errs[i].mode == 7) {
                    CHECK(hex_decode("b11a103dadbb2cb9845d43a4f520501c",
                                     sa, sizeof(sa)) == 16u);
                }
            } else if (errs[i].mode == 8) {
                se_len = 48u;
                CHECK(hex_decode("dbe3d15ea479e6a1dd57fd68a0be45d4",
                                 sa, sizeof(sa)) == 16u);
            } else {
                se_len = 17u;
                CHECK(hex_decode("588dcc8bc28b9da0d8c5973165828ef9",
                                 sa, sizeof(sa)) == 16u);
            }
            o_hmac_ext(&ext, plat_pub, se, se_len, sa, sizeof(sa), 0, 0u);
        } else if (errs[i].mode == 9) {
            memset(ext.b, 0, sizeof(ext.b));
            ext.n = 0u;
            o_map(&ext, 1u);
            o_text(&ext, "hmac-secret");
            o_map(&ext, 3u);
            o_uint(&ext, 1u);
            o_cose_key(&ext, plat_pub, -25);
            o_uint(&ext, 2u);
            o_text(&ext, "not-bytes");
            o_uint(&ext, 3u);
            o_bytes(&ext, salt_auth, auth_len);
        } else if (errs[i].mode == 10) {
            o_hmac_ext(&ext, plat_pub, salt_enc, enc_len, bad_auth,
                       auth_len - 1u, 0, 0u);
        } else if (errs[i].mode == 11) {
            o_map(&ext, 1u);
            o_text(&ext, "hmac-secret");
            o_map(&ext, 2u);
            o_uint(&ext, 2u);
            o_bytes(&ext, salt_enc, enc_len);
            o_uint(&ext, 3u);
            o_bytes(&ext, salt_auth, auth_len);
        } else if (errs[i].mode == 12) {
            o_map(&ext, 1u);
            o_text(&ext, "hmac-secret");
            o_map(&ext, 2u);
            o_uint(&ext, 1u);
            o_cose_key(&ext, plat_pub, -25);
            o_uint(&ext, 3u);
            o_bytes(&ext, salt_auth, auth_len);
        } else if (errs[i].mode == 13) {
            o_map(&ext, 1u);
            o_text(&ext, "hmac-secret");
            o_map(&ext, 2u);
            o_uint(&ext, 1u);
            o_cose_key(&ext, plat_pub, -25);
            o_uint(&ext, 2u);
            o_bytes(&ext, salt_enc, enc_len);
        }
        build_ga(&req, "example.com", handle, sizeof(handle), 0, ext.b,
                 ext.n);
        fido_ctap2_start_result_t start =
            fido_ctap2_start(&s, &ctx, req.b, req.n);
        CHECK(start == FIDO_CTAP2_START_RESPONSE);
        if (s.response_len != 1u || s.response[0] != errs[i].want) {
            fprintf(stderr, "hmac err mode %d: got %u want %u\n",
                    errs[i].mode, s.response_len, s.response[0]);
            failures++;
        }
        fido_ctap2_session_zeroize(&s);
    }
}

static void test_error_statuses_and_options(void)
{
    setup();
    fido_ctap2_ctx_t ctx = make_ctx();
    fido_ctap2_session_t s;
    obuf req;
    obuf raw;
    int64_t ed[1] = {FIDO_CTAP2_ALG_EDDSA};

    /* Missing required fields -> MISSING_PARAMETER. */
    memset(&raw, 0, sizeof(raw));
    o_uint(&raw, FIDO_CTAP2_CMD_MAKE_CREDENTIAL);
    o_map(&raw, 1u);
    o_uint(&raw, 1u);
    o_bytes(&raw, CDH, sizeof(CDH));
    fido_ctap2_start_result_t start =
        fido_ctap2_start(&s, &ctx, raw.b, raw.n);
    CHECK(start == FIDO_CTAP2_START_RESPONSE);
    expect_status(&s, s.response_len, FIDO_CTAP2_ERR_MISSING_PARAMETER);

    /* Wrong parameter type -> CBOR_UNEXPECTED_TYPE. */
    memset(&raw, 0, sizeof(raw));
    o_uint(&raw, FIDO_CTAP2_CMD_MAKE_CREDENTIAL);
    o_map(&raw, 1u);
    o_uint(&raw, 1u);
    o_text(&raw, "not-bytes");
    start = fido_ctap2_start(&s, &ctx, raw.b, raw.n);
    expect_status(&s, s.response_len, FIDO_CTAP2_ERR_CBOR_UNEXPECTED_TYPE);

    /* Unsupported algorithms. */
    int64_t rsa[1] = {-257};
    build_mc(&req, "example.com", rsa, 1u, 0, NULL, 0u);
    start = fido_ctap2_start(&s, &ctx, req.b, req.n);
    expect_status(&s, s.response_len, FIDO_CTAP2_ERR_UNSUPPORTED_ALGORITHM);
    int64_t none[1] = {-7};
    (void)none;

    /* MakeCredential options: rk=true unsupported, uv=true invalid (no
     * built-in UV), up=false invalid, unknown options ignored as absent. */
    struct {
        const char *key;
        int value;
        uint8_t want;
    } opts[] = {
        {"rk", 1, FIDO_CTAP2_ERR_UNSUPPORTED_OPTION},
        {"rk", 0, FIDO_CTAP2_OK},
        {"uv", 1, FIDO_CTAP2_ERR_INVALID_OPTION},
        {"uv", 0, FIDO_CTAP2_OK},
        {"up", 0, FIDO_CTAP2_ERR_INVALID_OPTION},
        {"foo", 1, FIDO_CTAP2_OK}, /* unknown option ignored */
        {"up", 1, FIDO_CTAP2_OK}, /* accepted, leads to pending UP */
    };
    for (size_t i = 0; i < sizeof(opts) / sizeof(opts[0]); i++) {
        memset(&raw, 0, sizeof(raw));
        o_uint(&raw, FIDO_CTAP2_CMD_MAKE_CREDENTIAL);
        o_map(&raw, 5u);
        o_uint(&raw, 1u);
        o_bytes(&raw, CDH, sizeof(CDH));
        o_uint(&raw, 2u);
        o_rp(&raw, "example.com");
        o_uint(&raw, 3u);
        o_user(&raw);
        o_uint(&raw, 4u);
        o_pubkey_params(&raw, ed, 1u);
        o_uint(&raw, 7u);
        o_map(&raw, 1u);
        o_text(&raw, opts[i].key);
        o_bool(&raw, opts[i].value);
        start = fido_ctap2_start(&s, &ctx, raw.b, raw.n);
        if (opts[i].want == FIDO_CTAP2_OK) {
            CHECK(start == FIDO_CTAP2_START_NEED_PRESENCE);
            fido_ctap2_session_zeroize(&s);
        } else {
            CHECK(start == FIDO_CTAP2_START_RESPONSE);
            expect_status(&s, s.response_len, opts[i].want);
        }
    }
    /* Wrong option value type -> CBOR_UNEXPECTED_TYPE. */
    memset(&raw, 0, sizeof(raw));
    o_uint(&raw, FIDO_CTAP2_CMD_MAKE_CREDENTIAL);
    o_map(&raw, 5u);
    o_uint(&raw, 1u);
    o_bytes(&raw, CDH, sizeof(CDH));
    o_uint(&raw, 2u);
    o_rp(&raw, "example.com");
    o_uint(&raw, 3u);
    o_user(&raw);
    o_uint(&raw, 4u);
    o_pubkey_params(&raw, ed, 1u);
    o_uint(&raw, 7u);
    o_map(&raw, 1u);
    o_text(&raw, "up");
    o_uint(&raw, 1u);
    start = fido_ctap2_start(&s, &ctx, raw.b, raw.n);
    expect_status(&s, s.response_len, FIDO_CTAP2_ERR_CBOR_UNEXPECTED_TYPE);

    /* Unknown option values are skipped regardless of type (forward-compat). */
    memset(&raw, 0, sizeof(raw));
    o_uint(&raw, FIDO_CTAP2_CMD_MAKE_CREDENTIAL);
    o_map(&raw, 5u);
    o_uint(&raw, 1u);
    o_bytes(&raw, CDH, sizeof(CDH));
    o_uint(&raw, 2u);
    o_rp(&raw, "example.com");
    o_uint(&raw, 3u);
    o_user(&raw);
    o_uint(&raw, 4u);
    o_pubkey_params(&raw, ed, 1u);
    o_uint(&raw, 7u);
    o_map(&raw, 1u);
    o_text(&raw, "futureOption");
    o_text(&raw, "ignored");
    start = fido_ctap2_start(&s, &ctx, raw.b, raw.n);
    CHECK(start == FIDO_CTAP2_START_NEED_PRESENCE);
    fido_ctap2_session_zeroize(&s);

    /* PIN parameters produce PIN_REQUIRED (no clientPIN support). */
    for (uint64_t key = 8u; key <= 9u; key++) {
        memset(&raw, 0, sizeof(raw));
        o_uint(&raw, FIDO_CTAP2_CMD_MAKE_CREDENTIAL);
        o_map(&raw, 5u);
        o_uint(&raw, 1u);
        o_bytes(&raw, CDH, sizeof(CDH));
        o_uint(&raw, 2u);
        o_rp(&raw, "example.com");
        o_uint(&raw, 3u);
        o_user(&raw);
        o_uint(&raw, 4u);
        o_pubkey_params(&raw, ed, 1u);
        o_uint(&raw, key);
        if (key == 8u) {
            o_bytes(&raw, (const uint8_t *)"x", 1u);
        } else {
            o_uint(&raw, 1u);
        }
        start = fido_ctap2_start(&s, &ctx, raw.b, raw.n);
        expect_status(&s, s.response_len, FIDO_CTAP2_ERR_PIN_REQUIRED);
    }

    /* getAssertion option errors with a valid credential. */
    uint8_t handle[FIDO_CTAP2_CRED_ID_SIZE];
    CHECK(hex_decode(ED_HANDLE_HMAC, handle, sizeof(handle)) == FIDO_CTAP2_CRED_ID_SIZE);
    struct {
        const char *key;
        int value;
        uint8_t want;
    } gopts[] = {
        {"uv", 1, FIDO_CTAP2_ERR_INVALID_OPTION},
        {"uv", 0, FIDO_CTAP2_OK},
        {"up", 0, FIDO_CTAP2_ERR_UNSUPPORTED_OPTION},
        {"rk", 1, FIDO_CTAP2_ERR_UNSUPPORTED_OPTION},
        {"rk", 0, FIDO_CTAP2_ERR_UNSUPPORTED_OPTION},
        {"foo", 0, FIDO_CTAP2_OK}, /* unknown option ignored */
        {"up", 1, FIDO_CTAP2_OK},
    };
    for (size_t i = 0; i < sizeof(gopts) / sizeof(gopts[0]); i++) {
        memset(&raw, 0, sizeof(raw));
        o_uint(&raw, FIDO_CTAP2_CMD_GET_ASSERTION);
        o_map(&raw, 4u);
        o_uint(&raw, 1u);
        o_text(&raw, "example.com");
        o_uint(&raw, 2u);
        o_bytes(&raw, CDH, sizeof(CDH));
        o_uint(&raw, 3u);
        o_arr(&raw, 1u);
        o_descriptor(&raw, handle, sizeof(handle));
        o_uint(&raw, 5u);
        o_map(&raw, 1u);
        o_text(&raw, gopts[i].key);
        o_bool(&raw, gopts[i].value);
        start = fido_ctap2_start(&s, &ctx, raw.b, raw.n);
        if (gopts[i].want == FIDO_CTAP2_OK) {
            CHECK(start == FIDO_CTAP2_START_NEED_PRESENCE);
            fido_ctap2_session_zeroize(&s);
        } else {
            CHECK(start == FIDO_CTAP2_START_RESPONSE);
            expect_status(&s, s.response_len, gopts[i].want);
        }
    }
    /* Explicit command distinction for up=false: MakeCredential returns
     * INVALID_OPTION while GetAssertion returns UNSUPPORTED_OPTION because
     * no-UP/pre-flight assertions are intentionally unsupported. */
    for (int mc = 1; mc >= 0; mc--) {
        memset(&raw, 0, sizeof(raw));
        if (mc) {
            o_uint(&raw, FIDO_CTAP2_CMD_MAKE_CREDENTIAL);
            o_map(&raw, 5u);
            o_uint(&raw, 1u);
            o_bytes(&raw, CDH, sizeof(CDH));
            o_uint(&raw, 2u);
            o_rp(&raw, "example.com");
            o_uint(&raw, 3u);
            o_user(&raw);
            o_uint(&raw, 4u);
            o_pubkey_params(&raw, ed, 1u);
            o_uint(&raw, 7u);
        } else {
            o_uint(&raw, FIDO_CTAP2_CMD_GET_ASSERTION);
            o_map(&raw, 4u);
            o_uint(&raw, 1u);
            o_text(&raw, "example.com");
            o_uint(&raw, 2u);
            o_bytes(&raw, CDH, sizeof(CDH));
            o_uint(&raw, 3u);
            o_arr(&raw, 1u);
            o_descriptor(&raw, handle, sizeof(handle));
            o_uint(&raw, 5u);
        }
        o_map(&raw, 1u);
        o_text(&raw, "up");
        o_bool(&raw, 0);
        start = fido_ctap2_start(&s, &ctx, raw.b, raw.n);
        CHECK(start == FIDO_CTAP2_START_RESPONSE);
        expect_status(&s, s.response_len,
                      mc ? FIDO_CTAP2_ERR_INVALID_OPTION
                         : FIDO_CTAP2_ERR_UNSUPPORTED_OPTION);
    }
    /* Unknown getAssertion option values are skipped regardless of type. */
    memset(&raw, 0, sizeof(raw));
    o_uint(&raw, FIDO_CTAP2_CMD_GET_ASSERTION);
    o_map(&raw, 4u);
    o_uint(&raw, 1u);
    o_text(&raw, "example.com");
    o_uint(&raw, 2u);
    o_bytes(&raw, CDH, sizeof(CDH));
    o_uint(&raw, 3u);
    o_arr(&raw, 1u);
    o_descriptor(&raw, handle, sizeof(handle));
    o_uint(&raw, 5u);
    o_map(&raw, 1u);
    o_text(&raw, "futureOption");
    o_bytes(&raw, (const uint8_t *)"ignored", 7u);
    start = fido_ctap2_start(&s, &ctx, raw.b, raw.n);
    CHECK(start == FIDO_CTAP2_START_NEED_PRESENCE);
    fido_ctap2_session_zeroize(&s);
    /* PIN keys on getAssertion. */
    for (uint64_t key = 6u; key <= 7u; key++) {
        memset(&raw, 0, sizeof(raw));
        o_uint(&raw, FIDO_CTAP2_CMD_GET_ASSERTION);
        o_map(&raw, 4u);
        o_uint(&raw, 1u);
        o_text(&raw, "example.com");
        o_uint(&raw, 2u);
        o_bytes(&raw, CDH, sizeof(CDH));
        o_uint(&raw, 3u);
        o_arr(&raw, 1u);
        o_descriptor(&raw, handle, sizeof(handle));
        o_uint(&raw, key);
        if (key == 6u) {
            o_bytes(&raw, (const uint8_t *)"x", 1u);
        } else {
            o_uint(&raw, 1u);
        }
        start = fido_ctap2_start(&s, &ctx, raw.b, raw.n);
        expect_status(&s, s.response_len, FIDO_CTAP2_ERR_PIN_REQUIRED);
    }
    fido_ctap2_session_zeroize(&s);
}

static void test_exclude_list_and_up_results(void)
{
    setup();
    fido_ctap2_ctx_t ctx = make_ctx();
    fido_ctap2_session_t s;
    obuf req;
    int64_t ed[1] = {FIDO_CTAP2_ALG_EDDSA};
    uint8_t handle[FIDO_CTAP2_CRED_ID_SIZE];
    CHECK(hex_decode(ED_HANDLE_HMAC, handle, sizeof(handle)) == FIDO_CTAP2_CRED_ID_SIZE);

    /* excludeList match waits for UP, then returns CREDENTIAL_EXCLUDED. */
    build_mc(&req, "example.com", ed, 1u, 1, handle, sizeof(handle));
    fido_ctap2_start_result_t start =
        fido_ctap2_start(&s, &ctx, req.b, req.n);
    CHECK(start == FIDO_CTAP2_START_NEED_PRESENCE);
    CHECK(s.excluded);
    CHECK(fido_ctap2_confirm(&s, FIDO_CTAP2_UP_CONFIRMED) == FIDO_OK);
    expect_status(&s, s.response_len, FIDO_CTAP2_ERR_CREDENTIAL_EXCLUDED);
    fido_ctap2_session_zeroize(&s);

    /* excludeList match returns CREDENTIAL_EXCLUDED even when UP is denied,
     * cancelled or timed out; the privacy prompt flow still ran first. */
    const fido_ctap2_up_result_t excluded_ups[] = {
        FIDO_CTAP2_UP_CANCELLED,
        FIDO_CTAP2_UP_DECLINED,
        FIDO_CTAP2_UP_TIMED_OUT,
    };
    for (size_t i = 0; i < sizeof(excluded_ups) / sizeof(excluded_ups[0]);
         i++) {
        build_mc(&req, "example.com", ed, 1u, 1, handle, sizeof(handle));
        start = fido_ctap2_start(&s, &ctx, req.b, req.n);
        CHECK(start == FIDO_CTAP2_START_NEED_PRESENCE);
        CHECK(s.excluded);
        CHECK(fido_ctap2_confirm(&s, excluded_ups[i]) == FIDO_OK);
        expect_status(&s, s.response_len,
                      FIDO_CTAP2_ERR_CREDENTIAL_EXCLUDED);
        fido_ctap2_session_zeroize(&s);
    }

    /* excludeList for another RP does not match. */
    build_mc(&req, "other.example", ed, 1u, 1, handle, sizeof(handle));
    start = fido_ctap2_start(&s, &ctx, req.b, req.n);
    CHECK(start == FIDO_CTAP2_START_NEED_PRESENCE);
    CHECK(!s.excluded);
    fido_ctap2_session_zeroize(&s);

    /* Confirmation failure mappings for all actions. */
    const struct {
        fido_ctap2_up_result_t up;
        uint8_t want;
    } ups[] = {
        {FIDO_CTAP2_UP_CANCELLED, FIDO_CTAP2_ERR_OPERATION_DENIED},
        {FIDO_CTAP2_UP_DECLINED, FIDO_CTAP2_ERR_OPERATION_DENIED},
        {FIDO_CTAP2_UP_TIMED_OUT, FIDO_CTAP2_ERR_USER_ACTION_TIMEOUT},
        {FIDO_CTAP2_UP_ERROR, FIDO_CTAP2_ERR_OTHER},
    };
    for (size_t i = 0; i < sizeof(ups) / sizeof(ups[0]); i++) {
        build_mc(&req, "example.com", ed, 1u, 0, NULL, 0u);
        start = fido_ctap2_start(&s, &ctx, req.b, req.n);
        CHECK(start == FIDO_CTAP2_START_NEED_PRESENCE);
        CHECK(fido_ctap2_confirm(&s, ups[i].up) == FIDO_OK);
        expect_status(&s, s.response_len, ups[i].want);
        fido_ctap2_session_zeroize(&s);
    }

    /* getAssertion timeout/cancel must not consume the counter. */
    int before = g_counter_calls;
    build_ga(&req, "example.com", handle, sizeof(handle), 0, NULL, 0u);
    start = fido_ctap2_start(&s, &ctx, req.b, req.n);
    CHECK(start == FIDO_CTAP2_START_NEED_PRESENCE);
    CHECK(fido_ctap2_confirm(&s, FIDO_CTAP2_UP_TIMED_OUT) == FIDO_OK);
    expect_status(&s, s.response_len, FIDO_CTAP2_ERR_USER_ACTION_TIMEOUT);
    CHECK(g_counter_calls == before);
    fido_ctap2_session_zeroize(&s);

    /* Counter failure -> OTHER, no signature. */
    g_counter_rc = FIDO_ERR_IO;
    build_ga(&req, "example.com", handle, sizeof(handle), 0, NULL, 0u);
    start = fido_ctap2_start(&s, &ctx, req.b, req.n);
    CHECK(start == FIDO_CTAP2_START_NEED_PRESENCE);
    CHECK(fido_ctap2_confirm(&s, FIDO_CTAP2_UP_CONFIRMED) == FIDO_OK);
    expect_status(&s, s.response_len, FIDO_CTAP2_ERR_OTHER);
    g_counter_rc = FIDO_OK;
    fido_ctap2_session_zeroize(&s);

    /* Disabled/storage error policy applies to make/get, not getInfo/reset. */
    ctx.enabled = false;
    build_mc(&req, "example.com", ed, 1u, 0, NULL, 0u);
    start = fido_ctap2_start(&s, &ctx, req.b, req.n);
    expect_status(&s, s.response_len, FIDO_CTAP2_ERR_OPERATION_DENIED);
    build_ga(&req, "example.com", handle, sizeof(handle), 0, NULL, 0u);
    start = fido_ctap2_start(&s, &ctx, req.b, req.n);
    expect_status(&s, s.response_len, FIDO_CTAP2_ERR_OPERATION_DENIED);
    ctx.enabled = true;
    ctx.storage_ok = false;
    build_mc(&req, "example.com", ed, 1u, 0, NULL, 0u);
    start = fido_ctap2_start(&s, &ctx, req.b, req.n);
    expect_status(&s, s.response_len, FIDO_CTAP2_ERR_OTHER);
    build_ga(&req, "example.com", handle, sizeof(handle), 0, NULL, 0u);
    start = fido_ctap2_start(&s, &ctx, req.b, req.n);
    expect_status(&s, s.response_len, FIDO_CTAP2_ERR_OTHER);
    fido_ctap2_session_zeroize(&s);
}

static void test_reset_and_session_helpers(void)
{
    setup();
    fido_ctap2_ctx_t ctx = make_ctx();
    fido_ctap2_session_t s;
    obuf cp;
    uint8_t old_ka_resp[FIDO_CTAP2_MAX_RESPONSE];
    uint16_t old_ka_len = 0u;
    build_clientpin(&cp, 1, 1u,
                    FIDO_CTAP2_CLIENTPIN_SUBCMD_GET_KEY_AGREEMENT);
    fido_ctap2_start_result_t start =
        fido_ctap2_start(&s, &ctx, cp.b, cp.n);
    CHECK(start == FIDO_CTAP2_START_RESPONSE);
    expect_response_hex(&s, GETKEYAGREEMENT_RESP);
    CHECK(g_key_agreement.ready);
    old_ka_len = s.response_len;
    memcpy(old_ka_resp, s.response, old_ka_len);
    fido_ctap2_session_zeroize(&s);

    static const uint8_t reset_req[] = {0x07, 0xA0};
    start = fido_ctap2_start(&s, &ctx, reset_req, sizeof(reset_req));
    CHECK(start == FIDO_CTAP2_START_NEED_PRESENCE);
    CHECK(s.action == FIDO_CTAP2_ACTION_RESET);
    CHECK(fido_ctap2_session_action(&s) == FIDO_CTAP2_ACTION_RESET);
    CHECK(fido_ctap2_session_rp_hash(&s) != NULL);
    CHECK(fido_ctap2_confirm(&s, FIDO_CTAP2_UP_CONFIRMED) == FIDO_OK);
    uint16_t len = 0u;
    const uint8_t *resp = fido_ctap2_session_response(&s, &len);
    CHECK(resp != NULL && len == 2u && resp[0] == 0x00u && resp[1] == 0xA0u);
    fido_ctap2_key_agreement_t zero_ka;
    memset(&zero_ka, 0, sizeof(zero_ka));
    CHECK(memcmp(&g_key_agreement, &zero_ka, sizeof(zero_ka)) == 0);
    CHECK(!g_key_agreement.ready);
    /* Next use after reset regenerates a fresh keypair. */
    g_rng_byte = 0x22u;
    start = fido_ctap2_start(&s, &ctx, cp.b, cp.n);
    CHECK(start == FIDO_CTAP2_START_RESPONSE);
    CHECK(s.response_len != old_ka_len ||
          memcmp(s.response, old_ka_resp, old_ka_len) != 0);
    CHECK(g_key_agreement.ready);
    g_rng_byte = 0x11u;

    /* Cancel reset. */
    start = fido_ctap2_start(&s, &ctx, reset_req, sizeof(reset_req));
    CHECK(start == FIDO_CTAP2_START_NEED_PRESENCE);
    CHECK(fido_ctap2_confirm(&s, FIDO_CTAP2_UP_CANCELLED) == FIDO_OK);
    expect_status(&s, s.response_len, FIDO_CTAP2_ERR_OPERATION_DENIED);

    /* Non-empty reset params -> INVALID_CBOR; non-map -> type error. */
    static const uint8_t reset_nonempty[] = {0x07, 0xA1, 0x00, 0x00};
    static const uint8_t reset_arr[] = {0x07, 0x80};
    start = fido_ctap2_start(&s, &ctx, reset_nonempty,
                             sizeof(reset_nonempty));
    expect_status(&s, s.response_len, FIDO_CTAP2_ERR_INVALID_CBOR);
    start = fido_ctap2_start(&s, &ctx, reset_arr, sizeof(reset_arr));
    expect_status(&s, s.response_len, FIDO_CTAP2_ERR_CBOR_UNEXPECTED_TYPE);

    /* set_status fails a pending reset after store erase error. */
    start = fido_ctap2_start(&s, &ctx, reset_req, sizeof(reset_req));
    CHECK(start == FIDO_CTAP2_START_NEED_PRESENCE);
    fido_ctap2_set_status(&s, FIDO_CTAP2_ERR_OTHER);
    expect_status(&s, s.response_len, FIDO_CTAP2_ERR_OTHER);

    /* Confirm in wrong state and zeroize. */
    CHECK(fido_ctap2_confirm(&s, FIDO_CTAP2_UP_CONFIRMED) ==
          FIDO_ERR_STATE);
    fido_ctap2_session_zeroize(&s);
    uint8_t zero[sizeof(s)];
    memset(zero, 0, sizeof(zero));
    CHECK(memcmp(&s, zero, sizeof(s)) == 0);
    CHECK(s.state == 0u && s.response_len == 0u);
    CHECK(fido_ctap2_session_response(&s, &len) == NULL && len == 0u);
    CHECK(fido_ctap2_confirm(NULL, FIDO_CTAP2_UP_CONFIRMED) != FIDO_OK);
    CHECK(fido_ctap2_start(NULL, &ctx, reset_req, sizeof(reset_req)) ==
          FIDO_CTAP2_START_ERROR);
}

static void test_cred_handles(void)
{
    setup();
    fido_rng_t rng = g_rng;
    uint8_t seed[32];
    uint8_t rand_uv[32];
    uint8_t rand_no_uv[32];
    uint8_t handle[FIDO_CTAP2_CRED_ID_SIZE];
    uint8_t want[FIDO_CTAP2_CRED_ID_SIZE];
    uint8_t rp_hash[32];
    CHECK(fido_sha256((const uint8_t *)"example.com", 11u, rp_hash) ==
          FIDO_OK);
    memset(seed, 0x11, sizeof(seed));
    memset(rand_uv, 0x22, sizeof(rand_uv));
    memset(rand_no_uv, 0x33, sizeof(rand_no_uv));
    CHECK(hex_decode(CRED_HANDLE_RANDOM, want, sizeof(want)) ==
          FIDO_CTAP2_CRED_ID_SIZE);
    CHECK(fido_ctap2_cred_wrap(g_master, rp_hash, seed, true, rand_uv,
                               rand_no_uv, FIDO_CTAP2_ALG_EDDSA, &rng,
                               handle) == FIDO_OK);
    CHECK(memcmp(handle, want, sizeof(handle)) == 0);

    fido_ctap2_cred_t cred;
    CHECK(fido_ctap2_cred_unwrap(g_master, rp_hash, handle, sizeof(handle),
                                 &cred) == FIDO_OK);
    CHECK(cred.alg == FIDO_CTAP2_ALG_EDDSA && cred.hmac_enabled);
    CHECK(memcmp(cred.key, seed, 32u) == 0);
    CHECK(memcmp(cred.cred_random_with_uv, rand_uv, 32u) == 0);
    CHECK(memcmp(cred.cred_random_without_uv, rand_no_uv, 32u) == 0);
    CHECK(memcmp(cred.cred_random_with_uv, cred.cred_random_without_uv,
                 32u) != 0);
    fido_ctap2_cred_zeroize(&cred);

    /* hmac_enabled=false records the flags bit and exposes no CredRandom. */
    CHECK(hex_decode(CRED_HANDLE_NO_RANDOM_FLAG, want, sizeof(want)) ==
          FIDO_CTAP2_CRED_ID_SIZE);
    CHECK(fido_ctap2_cred_wrap(g_master, rp_hash, seed, false, rand_uv,
                               rand_no_uv, FIDO_CTAP2_ALG_EDDSA, &rng,
                               handle) == FIDO_OK);
    CHECK(memcmp(handle, want, sizeof(handle)) == 0);
    CHECK(fido_ctap2_cred_unwrap(g_master, rp_hash, handle, sizeof(handle),
                                 &cred) == FIDO_OK);
    CHECK(cred.alg == FIDO_CTAP2_ALG_EDDSA && !cred.hmac_enabled);
    uint8_t zeros[32];
    memset(zeros, 0, sizeof(zeros));
    CHECK(memcmp(cred.cred_random_with_uv, zeros, 32u) == 0);
    CHECK(memcmp(cred.cred_random_without_uv, zeros, 32u) == 0);
    fido_ctap2_cred_zeroize(&cred);

    /* Wrong RP, tampered handle, wrong master key, wrong length fail. */
    uint8_t other_rp[32];
    CHECK(fido_sha256((const uint8_t *)"other.example", 13u, other_rp) ==
          FIDO_OK);
    CHECK(fido_ctap2_cred_unwrap(g_master, other_rp, handle, sizeof(handle),
                                 &cred) != FIDO_OK);
    uint8_t tampered[FIDO_CTAP2_CRED_ID_SIZE];
    memcpy(tampered, handle, sizeof(tampered));
    tampered[20] ^= 0x01u;
    CHECK(fido_ctap2_cred_unwrap(g_master, rp_hash, tampered,
                                 sizeof(tampered), &cred) != FIDO_OK);
    uint8_t wrong_master[32];
    memset(wrong_master, 0xBB, sizeof(wrong_master));
    CHECK(fido_ctap2_cred_unwrap(wrong_master, rp_hash, handle,
                                 sizeof(handle), &cred) != FIDO_OK);
    CHECK(fido_ctap2_cred_unwrap(g_master, rp_hash, handle,
                                 sizeof(handle) - 1u, &cred) != FIDO_OK);
    tampered[20] = handle[20];
    tampered[3] |= 0x80u; /* reserved flags bits */
    CHECK(fido_ctap2_cred_unwrap(g_master, rp_hash, tampered,
                                 sizeof(tampered), &cred) != FIDO_OK);

    /* ES256 rejects invalid scalar; accepts valid ES256 handle vector. */
    uint8_t bad_scalar[32];
    memset(bad_scalar, 0, sizeof(bad_scalar));
    CHECK(fido_ctap2_cred_wrap(g_master, rp_hash, bad_scalar, false,
                               rand_uv, rand_no_uv, FIDO_CTAP2_ALG_ES256,
                               &rng, handle) != FIDO_OK);
    uint8_t es_scalar[32];
    uint8_t rand11[32];
    memset(es_scalar, 0x11, sizeof(es_scalar));
    memset(rand11, 0x11, sizeof(rand11));
    CHECK(hex_decode(ES_HANDLE_HMAC, want, sizeof(want)) ==
          FIDO_CTAP2_CRED_ID_SIZE);
    CHECK(fido_ctap2_cred_wrap(g_master, rp_hash, es_scalar, true, rand11,
                               rand11, FIDO_CTAP2_ALG_ES256, &rng,
                               handle) == FIDO_OK);
    CHECK(memcmp(handle, want, sizeof(handle)) == 0);
    CHECK(fido_ctap2_cred_unwrap(g_master, rp_hash, handle, sizeof(handle),
                                 &cred) == FIDO_OK);
    CHECK(cred.alg == FIDO_CTAP2_ALG_ES256 && cred.hmac_enabled);
    CHECK(memcmp(cred.cred_random_with_uv, rand11, 32u) == 0);
    CHECK(memcmp(cred.cred_random_without_uv, rand11, 32u) == 0);
    fido_ctap2_cred_zeroize(&cred);
    /* ES alg byte mismatch in handle fails authentication. */
    memcpy(tampered, handle, sizeof(tampered));
    tampered[3] ^= FIDO_CTAP2_CRED_FLAG_EDDSA;
    CHECK(fido_ctap2_cred_unwrap(g_master, rp_hash, tampered,
                                 sizeof(tampered), &cred) != FIDO_OK);
}

int main(void)
{
    test_getinfo_and_commands();
    test_clientpin_and_key_agreement();
    test_makecredential_eddsa_vectors();
    test_makecredential_es256();
    test_getassertion_eddsa_and_counter();
    test_getassertion_es256();
    test_hmac_secret_vectors();
    test_hmac_secret_errors();
    test_error_statuses_and_options();
    test_exclude_list_and_up_results();
    test_reset_and_session_helpers();
    test_cred_handles();
    if (failures > 0) {
        fprintf(stderr, "FIDO CTAP2 tests failed: %d\n", failures);
        return 1;
    }
    printf("FIDO CTAP2 tests passed\n");
    return 0;
}
