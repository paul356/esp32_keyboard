/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Self-contained RFC 8032 Ed25519 implementation.
 */

#include "fido_ed25519.h"

#include <string.h>

/* ------------------------------------------------------------------------- */
/* Secure zeroization                                                         */
/* ------------------------------------------------------------------------- */

static void secure_zero(void *p, size_t len)
{
    volatile uint8_t *v = (volatile uint8_t *)p;
    while (len-- > 0u) {
        *v++ = 0u;
    }
}

/* ------------------------------------------------------------------------- */
/* SHA-512                                                                    */
/* ------------------------------------------------------------------------- */

typedef struct {
    uint64_t h[8];
    uint64_t total;
    uint8_t buf[128];
    size_t buflen;
} sha512_ctx_t;

static const uint64_t SHA512_K[80] = {
    0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL,
    0xe9b5dba58189dbbcULL, 0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL,
    0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL, 0xd807aa98a3030242ULL,
    0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
    0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL,
    0xc19bf174cf692694ULL, 0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL,
    0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL, 0x2de92c6f592b0275ULL,
    0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
    0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL,
    0xbf597fc7beef0ee4ULL, 0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL,
    0x06ca6351e003826fULL, 0x142929670a0e6e70ULL, 0x27b70a8546d22ffcULL,
    0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
    0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL,
    0x92722c851482353bULL, 0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL,
    0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL, 0xd192e819d6ef5218ULL,
    0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
    0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL,
    0x34b0bcb5e19b48a8ULL, 0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL,
    0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL, 0x748f82ee5defb2fcULL,
    0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
    0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL,
    0xc67178f2e372532bULL, 0xca273eceea26619cULL, 0xd186b8c721c0c207ULL,
    0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL, 0x06f067aa72176fbaULL,
    0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
    0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL,
    0x431d67c49c100d4cULL, 0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL,
    0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL,
};

static uint64_t rotr64(uint64_t x, unsigned n)
{
    return (x >> n) | (x << (64u - n));
}

static uint64_t load_be64(const uint8_t *p)
{
    uint64_t v = 0u;
    for (unsigned i = 0; i < 8u; i++) {
        v = (v << 8) | p[i];
    }
    return v;
}

static void store_be64(uint8_t *p, uint64_t v)
{
    for (unsigned i = 0; i < 8u; i++) {
        p[7u - i] = (uint8_t)v;
        v >>= 8;
    }
}

static void sha512_compress(sha512_ctx_t *c, const uint8_t block[128])
{
    uint64_t w[80];
    for (unsigned i = 0; i < 16u; i++) {
        w[i] = load_be64(block + 8u * i);
    }
    for (unsigned i = 16u; i < 80u; i++) {
        uint64_t s0 = rotr64(w[i - 15u], 1u) ^ rotr64(w[i - 15u], 8u) ^
                      (w[i - 15u] >> 7);
        uint64_t s1 = rotr64(w[i - 2u], 19u) ^ rotr64(w[i - 2u], 61u) ^
                      (w[i - 2u] >> 6);
        w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
    }

    uint64_t a = c->h[0];
    uint64_t b = c->h[1];
    uint64_t cc = c->h[2];
    uint64_t d = c->h[3];
    uint64_t e = c->h[4];
    uint64_t f = c->h[5];
    uint64_t g = c->h[6];
    uint64_t h = c->h[7];
    for (unsigned i = 0; i < 80u; i++) {
        uint64_t S1 = rotr64(e, 14u) ^ rotr64(e, 18u) ^ rotr64(e, 41u);
        uint64_t ch = (e & f) ^ ((~e) & g);
        uint64_t t1 = h + S1 + ch + SHA512_K[i] + w[i];
        uint64_t S0 = rotr64(a, 28u) ^ rotr64(a, 34u) ^ rotr64(a, 39u);
        uint64_t maj = (a & b) ^ (a & cc) ^ (b & cc);
        uint64_t t2 = S0 + maj;
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = cc;
        cc = b;
        b = a;
        a = t1 + t2;
    }
    c->h[0] += a;
    c->h[1] += b;
    c->h[2] += cc;
    c->h[3] += d;
    c->h[4] += e;
    c->h[5] += f;
    c->h[6] += g;
    c->h[7] += h;
}

static void sha512_init(sha512_ctx_t *c)
{
    c->h[0] = 0x6a09e667f3bcc908ULL;
    c->h[1] = 0xbb67ae8584caa73bULL;
    c->h[2] = 0x3c6ef372fe94f82bULL;
    c->h[3] = 0xa54ff53a5f1d36f1ULL;
    c->h[4] = 0x510e527fade682d1ULL;
    c->h[5] = 0x9b05688c2b3e6c1fULL;
    c->h[6] = 0x1f83d9abfb41bd6bULL;
    c->h[7] = 0x5be0cd19137e2179ULL;
    c->total = 0u;
    c->buflen = 0u;
}

static void sha512_update(sha512_ctx_t *c, const uint8_t *data, size_t len)
{
    if (len == 0u) {
        return;
    }
    c->total += (uint64_t)len;
    while (len > 0u) {
        size_t take = sizeof(c->buf) - c->buflen;
        if (take > len) {
            take = len;
        }
        memcpy(c->buf + c->buflen, data, take);
        c->buflen += take;
        data += take;
        len -= take;
        if (c->buflen == sizeof(c->buf)) {
            sha512_compress(c, c->buf);
            c->buflen = 0u;
        }
    }
}

static void sha512_final(sha512_ctx_t *c, uint8_t out[64])
{
    uint64_t bits = c->total << 3;
    uint64_t high = c->total >> 61;
    uint8_t pad[128];
    memset(pad, 0, sizeof(pad));
    pad[0] = 0x80u;
    size_t pad_len = (c->buflen < 112u) ? (112u - c->buflen)
                                        : (240u - c->buflen);
    sha512_update(c, pad, pad_len);
    uint8_t lenbuf[16];
    store_be64(lenbuf, high);
    store_be64(lenbuf + 8u, bits);
    size_t saved_buflen = c->buflen;
    (void)saved_buflen;
    /* Append the 128-bit length directly without altering c->total. */
    memcpy(c->buf + c->buflen, lenbuf, sizeof(lenbuf));
    c->buflen += sizeof(lenbuf);
    if (c->buflen == sizeof(c->buf)) {
        sha512_compress(c, c->buf);
        c->buflen = 0u;
    }
    for (unsigned i = 0; i < 8u; i++) {
        store_be64(out + 8u * i, c->h[i]);
    }
    secure_zero(c, sizeof(*c));
}

/* ------------------------------------------------------------------------- */
/* Field arithmetic modulo p = 2^255 - 19 (16 x 16-bit limbs)                */
/* ------------------------------------------------------------------------- */

typedef int64_t gf[16];

static const gf GF0 = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
static const gf GF1 = {1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
static const gf FE_D = {0x78a3, 0x1359, 0x4dca, 0x75eb, 0xd8ab, 0x4141,
                        0x0a4d, 0x0070, 0xe898, 0x7779, 0x4079, 0x8cc7,
                        0xfe73, 0x2b6f, 0x6cee, 0x5203};
static const gf FE_D2 = {0xf159, 0x26b2, 0x9b94, 0xebd6, 0xb156, 0x8283,
                         0x149a, 0x00e0, 0xd130, 0xeef3, 0x80f2, 0x198e,
                         0xfce7, 0x56df, 0xd9dc, 0x2406};
static const gf FE_I = {0xa0b0, 0x4a0e, 0x1b27, 0xc4ee, 0xe478, 0xad2f,
                        0x1806, 0x2f43, 0xd7a7, 0x3dfb, 0x0099, 0x2b4d,
                        0xdf0b, 0x4fc1, 0x2480, 0x2b83};
static const gf FE_X = {0xd51a, 0x8f25, 0x2d60, 0xc956, 0xa7b2, 0x9525,
                        0xc760, 0x692c, 0xdc5c, 0xfdd6, 0xe231, 0xc0a4,
                        0x53fe, 0xcd6e, 0x36d3, 0x2169};
static const gf FE_Y = {0x6658, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666,
                        0x6666, 0x6666, 0x6666, 0x6666, 0x6666, 0x6666,
                        0x6666, 0x6666, 0x6666, 0x6666};

static void gf_copy(gf r, const gf a)
{
    for (int i = 0; i < 16; i++) {
        r[i] = a[i];
    }
}

static void gf_car(gf o)
{
    for (int i = 0; i < 16; i++) {
        o[i] += (1LL << 16);
        int64_t c = o[i] >> 16;
        o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
        o[i] -= c << 16;
    }
}

static void gf_sel(gf p, gf q, int b)
{
    int64_t c = ~(int64_t)(b - 1);
    for (int i = 0; i < 16; i++) {
        int64_t t = c & (p[i] ^ q[i]);
        p[i] ^= t;
        q[i] ^= t;
    }
}

static void gf_pack(uint8_t o[32], const gf n)
{
    gf m;
    gf t;
    gf_copy(t, n);
    gf_car(t);
    gf_car(t);
    gf_car(t);
    for (int j = 0; j < 2; j++) {
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; i++) {
            m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        int b = (int)((m[15] >> 16) & 1);
        m[14] &= 0xffff;
        gf_sel(t, m, 1 - b);
    }
    for (int i = 0; i < 16; i++) {
        o[2 * i] = (uint8_t)(t[i] & 0xff);
        o[2 * i + 1] = (uint8_t)(t[i] >> 8);
    }
    secure_zero(t, sizeof(t));
    secure_zero(m, sizeof(m));
}

static void gf_unpack(gf o, const uint8_t n[32])
{
    for (int i = 0; i < 16; i++) {
        o[i] = (int64_t)n[2 * i] + ((int64_t)n[2 * i + 1] << 8);
    }
    o[15] &= 0x7fff;
}

static void gf_add(gf o, const gf a, const gf b)
{
    for (int i = 0; i < 16; i++) {
        o[i] = a[i] + b[i];
    }
}

static void gf_sub(gf o, const gf a, const gf b)
{
    for (int i = 0; i < 16; i++) {
        o[i] = a[i] - b[i];
    }
}

static void gf_mul(gf o, const gf a, const gf b)
{
    int64_t t[31];
    for (int i = 0; i < 31; i++) {
        t[i] = 0;
    }
    for (int i = 0; i < 16; i++) {
        for (int j = 0; j < 16; j++) {
            t[i + j] += a[i] * b[j];
        }
    }
    for (int i = 0; i < 15; i++) {
        t[i] += 38 * t[i + 16];
    }
    for (int i = 0; i < 16; i++) {
        o[i] = t[i];
    }
    gf_car(o);
    gf_car(o);
    secure_zero(t, sizeof(t));
}

static void gf_sq(gf o, const gf a)
{
    gf_mul(o, a, a);
}

static void gf_inv(gf o, const gf i)
{
    gf c;
    gf_copy(c, i);
    for (int a = 253; a >= 0; a--) {
        gf_sq(c, c);
        if (a != 2 && a != 4) {
            gf_mul(c, c, i);
        }
    }
    gf_copy(o, c);
    secure_zero(c, sizeof(c));
}

static void gf_pow2523(gf o, const gf i)
{
    gf c;
    gf_copy(c, i);
    for (int a = 250; a >= 0; a--) {
        gf_sq(c, c);
        if (a != 1) {
            gf_mul(c, c, i);
        }
    }
    gf_copy(o, c);
    secure_zero(c, sizeof(c));
}

static uint8_t gf_parity(const gf a)
{
    uint8_t d[32];
    gf_pack(d, a);
    return (uint8_t)(d[0] & 1u);
}

static int gf_neq(const gf a, const gf b)
{
    uint8_t c[32];
    uint8_t d[32];
    gf_pack(c, a);
    gf_pack(d, b);
    int diff = 0;
    for (int i = 0; i < 32; i++) {
        diff |= c[i] ^ d[i];
    }
    return diff != 0;
}

/* ------------------------------------------------------------------------- */
/* Extended Edwards point arithmetic                                         */
/* ------------------------------------------------------------------------- */

static __attribute__((noinline)) void pt_add(gf p[4], gf q[4])
{
    gf a, b, c, d, t, e, f, g, h;
    gf_sub(a, p[1], p[0]);
    gf_sub(t, q[1], q[0]);
    gf_mul(a, a, t);
    gf_add(b, p[0], p[1]);
    gf_add(t, q[0], q[1]);
    gf_mul(b, b, t);
    gf_mul(c, p[3], q[3]);
    gf_mul(c, c, FE_D2);
    gf_mul(d, p[2], q[2]);
    gf_add(d, d, d);
    gf_sub(e, b, a);
    gf_sub(f, d, c);
    gf_add(g, d, c);
    gf_add(h, b, a);
    gf_mul(p[0], e, f);
    gf_mul(p[1], h, g);
    gf_mul(p[2], g, f);
    gf_mul(p[3], e, h);
    secure_zero(a, sizeof(a));
    secure_zero(b, sizeof(b));
    secure_zero(c, sizeof(c));
    secure_zero(d, sizeof(d));
    secure_zero(t, sizeof(t));
    secure_zero(e, sizeof(e));
    secure_zero(f, sizeof(f));
    secure_zero(g, sizeof(g));
    secure_zero(h, sizeof(h));
}

static void pt_cswap(gf p[4], gf q[4], uint8_t b)
{
    for (int i = 0; i < 4; i++) {
        gf_sel(p[i], q[i], b);
    }
}

/* Canonical encoding check: masked y must be < p = 2^255 - 19. */
static int point_encoding_canonical(const uint8_t p[32])
{
    for (int i = 31; i >= 0; i--) {
        uint8_t b = p[i];
        if (i == 31) {
            b &= 0x7fu;
        }
        uint8_t limit = (i == 31) ? 0x7fu : ((i == 0) ? 0xedu : 0xffu);
        if (b < limit) {
            return 1;
        }
        if (b > limit) {
            return 0;
        }
    }
    return 0; /* y == p is non-canonical */
}

/* Strict verification: reject the 8-torsion subgroup (identity and other
 * small-order points) by checking [8]P == identity. */
static __attribute__((noinline)) int pt_is_small_order(const gf p[4])
{
    gf t[4];
    for (int i = 0; i < 4; i++) {
        gf_copy(t[i], p[i]);
    }
    pt_add(t, t);
    pt_add(t, t);
    pt_add(t, t);
    int identity = gf_neq(t[0], GF0) == 0 && gf_neq(t[1], t[2]) == 0 &&
                   gf_neq(t[3], GF0) == 0;
    secure_zero(t, sizeof(t));
    return identity;
}

static void pt_pack(uint8_t r[32], gf p[4])
{
    gf tx, ty, zi;
    gf_inv(zi, p[2]);
    gf_mul(tx, p[0], zi);
    gf_mul(ty, p[1], zi);
    gf_pack(r, ty);
    r[31] ^= (uint8_t)(gf_parity(tx) << 7);
    secure_zero(tx, sizeof(tx));
    secure_zero(ty, sizeof(ty));
    secure_zero(zi, sizeof(zi));
}

static __attribute__((noinline)) void pt_scalarmult(gf p[4], gf q[4],
                                                    const uint8_t s[32])
{
    gf_copy(p[0], GF0);
    gf_copy(p[1], GF1);
    gf_copy(p[2], GF1);
    gf_copy(p[3], GF0);
    for (int i = 255; i >= 0; i--) {
        uint8_t b = (uint8_t)((s[i / 8] >> (i & 7)) & 1);
        pt_cswap(p, q, b);
        pt_add(q, p);
        pt_add(p, p);
        pt_cswap(p, q, b);
    }
}

static __attribute__((noinline)) void pt_scalarbase(gf p[4],
                                                    const uint8_t s[32])
{
    gf q[4];
    gf_copy(q[0], FE_X);
    gf_copy(q[1], FE_Y);
    gf_copy(q[2], GF1);
    gf_mul(q[3], FE_X, FE_Y);
    pt_scalarmult(p, q, s);
    secure_zero(q, sizeof(q));
}

static __attribute__((noinline)) int pt_unpackneg(gf r[4],
                                                  const uint8_t p[32])
{
    if (!point_encoding_canonical(p)) {
        return -1;
    }
    gf t, chk, num, den, den2, den4, den6;
    int ret = -1;
    gf_copy(r[2], GF1);
    gf_unpack(r[1], p);
    gf_sq(num, r[1]);
    gf_mul(den, num, FE_D);
    gf_sub(num, num, r[2]);
    gf_add(den, r[2], den);
    gf_sq(den2, den);
    gf_sq(den4, den2);
    gf_mul(den6, den4, den2);
    gf_mul(t, den6, num);
    gf_mul(t, t, den);
    gf_pow2523(t, t);
    gf_mul(t, t, num);
    gf_mul(t, t, den);
    gf_mul(t, t, den);
    gf_mul(r[0], t, den);
    gf_sq(chk, r[0]);
    gf_mul(chk, chk, den);
    if (gf_neq(chk, num)) {
        gf_mul(r[0], r[0], FE_I);
    }
    gf_sq(chk, r[0]);
    gf_mul(chk, chk, den);
    if (gf_neq(chk, num)) {
        goto out;
    }
    /* x = 0 has a single canonical encoding: sign bit must be clear. */
    if (gf_neq(r[0], GF0) == 0 && (p[31] >> 7) != 0u) {
        goto out;
    }
    if (gf_parity(r[0]) == (uint8_t)(p[31] >> 7)) {
        gf_sub(r[0], GF0, r[0]);
    }
    gf_mul(r[3], r[0], r[1]);
    ret = 0;
out:
    secure_zero(t, sizeof(t));
    secure_zero(chk, sizeof(chk));
    secure_zero(num, sizeof(num));
    secure_zero(den, sizeof(den));
    secure_zero(den2, sizeof(den2));
    secure_zero(den4, sizeof(den4));
    secure_zero(den6, sizeof(den6));
    return ret;
}

/* ------------------------------------------------------------------------- */
/* Scalar arithmetic modulo L                                                */
/* ------------------------------------------------------------------------- */

static const uint8_t ORDER_L[32] = {
    0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58,
    0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10,
};

static int le_cmp(const uint8_t *a, const uint8_t *b, size_t n)
{
    for (size_t i = n; i > 0u; i--) {
        if (a[i - 1u] != b[i - 1u]) {
            return a[i - 1u] < b[i - 1u] ? -1 : 1;
        }
    }
    return 0;
}

static void le_sub(uint8_t *a, const uint8_t *b, size_t n)
{
    unsigned borrow = 0u;
    for (size_t i = 0; i < n; i++) {
        int v = (int)a[i] - (int)b[i] - (int)borrow;
        if (v < 0) {
            v += 256;
            borrow = 1u;
        } else {
            borrow = 0u;
        }
        a[i] = (uint8_t)v;
    }
}

/* NOTE: The reduction loop and le_cmp() use data-dependent branches
 * (conditional subtraction of L); this is a prototype implementation, not
 * constant-time, and must not be treated as side-channel hardened. */
static void scalar_reduce(uint8_t out[32], const uint8_t *in, size_t in_len)
{
    uint8_t rem[32];
    memset(rem, 0, sizeof(rem));
    for (size_t bit = in_len * 8u; bit > 0u; bit--) {
        uint8_t b = (uint8_t)((in[(bit - 1u) / 8u] >> ((bit - 1u) & 7u)) & 1u);
        unsigned carry = b;
        for (int i = 0; i < 32; i++) {
            unsigned v = ((unsigned)rem[i] << 1) | carry;
            rem[i] = (uint8_t)v;
            carry = v >> 8;
        }
        if (carry != 0u || le_cmp(rem, ORDER_L, 32) >= 0) {
            le_sub(rem, ORDER_L, 32);
        }
    }
    memcpy(out, rem, 32);
    secure_zero(rem, sizeof(rem));
}

static void scalar_mul_add_reduce(uint8_t out[32], const uint8_t a[32],
                                  const uint8_t b[32], const uint8_t add[32])
{
    uint32_t acc[68];
    memset(acc, 0, sizeof(acc));
    for (int i = 0; i < 32; i++) {
        for (int j = 0; j < 32; j++) {
            acc[i + j] += (uint32_t)a[i] * (uint32_t)b[j];
        }
    }
    for (int i = 0; i < 32; i++) {
        acc[i] += add[i];
    }
    uint8_t bytes[68];
    memset(bytes, 0, sizeof(bytes));
    uint64_t carry = 0u;
    for (int i = 0; i < 67; i++) {
        uint64_t v = (uint64_t)acc[i] + carry;
        bytes[i] = (uint8_t)(v & 0xffu);
        carry = v >> 8;
    }
    scalar_reduce(out, bytes, sizeof(bytes));
    secure_zero(acc, sizeof(acc));
    secure_zero(bytes, sizeof(bytes));
    secure_zero(&carry, sizeof(carry));
}

static void clamp_scalar(uint8_t s[32])
{
    s[0] &= 248u;
    s[31] &= 127u;
    s[31] |= 64u;
}

static void sha512_seed_prefix(const uint8_t seed[32], uint8_t h[64])
{
    sha512_ctx_t ctx;
    sha512_init(&ctx);
    sha512_update(&ctx, seed, 32u);
    sha512_final(&ctx, h);
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                 */
/* ------------------------------------------------------------------------- */

int fido_ed25519_public_key(const uint8_t seed[32], uint8_t pub[32])
{
    if (seed == NULL || pub == NULL) {
        return -1;
    }
    uint8_t h[64];
    uint8_t a[32];
    gf p[4];
    sha512_seed_prefix(seed, h);
    memcpy(a, h, 32u);
    clamp_scalar(a);
    pt_scalarbase(p, a);
    pt_pack(pub, p);
    secure_zero(h, sizeof(h));
    secure_zero(a, sizeof(a));
    secure_zero(p, sizeof(p));
    return 0;
}

int fido_ed25519_sign(const uint8_t seed[32], const uint8_t *msg, size_t len,
                      uint8_t sig[64])
{
    if (seed == NULL || sig == NULL || (len > 0u && msg == NULL)) {
        return -1;
    }
    uint8_t h[64];
    uint8_t a[32];
    uint8_t prefix[32];
    uint8_t pk[32];
    uint8_t r[32];
    uint8_t hram[32];
    uint8_t digest[64];
    uint8_t s[32];
    gf p[4];
    sha512_ctx_t ctx;

    sha512_seed_prefix(seed, h);
    memcpy(a, h, 32u);
    memcpy(prefix, h + 32u, 32u);
    clamp_scalar(a);

    pt_scalarbase(p, a);
    pt_pack(pk, p);

    sha512_init(&ctx);
    sha512_update(&ctx, prefix, sizeof(prefix));
    sha512_update(&ctx, msg, len);
    sha512_final(&ctx, digest);
    scalar_reduce(r, digest, sizeof(digest));

    pt_scalarbase(p, r);
    pt_pack(sig, p);

    sha512_init(&ctx);
    sha512_update(&ctx, sig, 32u);
    sha512_update(&ctx, pk, 32u);
    sha512_update(&ctx, msg, len);
    sha512_final(&ctx, digest);
    scalar_reduce(hram, digest, sizeof(digest));

    scalar_mul_add_reduce(s, hram, a, r);
    memcpy(sig + 32u, s, 32u);

    secure_zero(h, sizeof(h));
    secure_zero(a, sizeof(a));
    secure_zero(prefix, sizeof(prefix));
    secure_zero(pk, sizeof(pk));
    secure_zero(r, sizeof(r));
    secure_zero(hram, sizeof(hram));
    secure_zero(digest, sizeof(digest));
    secure_zero(s, sizeof(s));
    secure_zero(p, sizeof(p));
    return 0;
}

int fido_ed25519_verify(const uint8_t pub[32], const uint8_t *msg, size_t len,
                        const uint8_t sig[64])
{
    if (pub == NULL || sig == NULL || (len > 0u && msg == NULL)) {
        return -1;
    }
    if (le_cmp(sig + 32u, ORDER_L, 32) >= 0) {
        return -1;
    }
    uint8_t digest[64];
    uint8_t hram[32];
    gf q[4];
    gf p[4];
    gf r[4];
    uint8_t check[32];
    sha512_ctx_t ctx;

    if (pt_unpackneg(q, pub) != 0) {
        return -1;
    }
    if (pt_is_small_order(q)) {
        return -1;
    }
    /* Strict decoding of R: canonical y/x encoding and non-small order. */
    if (pt_unpackneg(r, sig) != 0) {
        return -1;
    }
    if (pt_is_small_order(r)) {
        return -1;
    }
    sha512_init(&ctx);
    sha512_update(&ctx, sig, 32u);
    sha512_update(&ctx, pub, 32u);
    sha512_update(&ctx, msg, len);
    sha512_final(&ctx, digest);
    scalar_reduce(hram, digest, sizeof(digest));

    pt_scalarmult(p, q, hram);
    pt_scalarbase(r, sig + 32u);
    pt_add(p, r);
    pt_pack(check, p);

    int diff = 0;
    for (int i = 0; i < 32; i++) {
        diff |= check[i] ^ sig[i];
    }
    secure_zero(digest, sizeof(digest));
    secure_zero(hram, sizeof(hram));
    secure_zero(q, sizeof(q));
    secure_zero(p, sizeof(p));
    secure_zero(r, sizeof(r));
    secure_zero(check, sizeof(check));
    return diff == 0 ? 0 : -1;
}
