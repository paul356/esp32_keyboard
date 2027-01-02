/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Strict definite-length CTAP2 canonical CBOR codec.
 */

#include "fido_ctap2_cbor.h"

#include <string.h>

typedef struct {
    const uint8_t *buf;
    size_t len;
    size_t pos;
    unsigned items;
    int error;
} cbor_validate_ctx_t;

static int validate_value(cbor_validate_ctx_t *ctx, unsigned depth);

static int validate_head(cbor_validate_ctx_t *ctx, uint8_t *major,
                         uint64_t *arg, size_t *header_len)
{
    if (ctx->pos >= ctx->len) {
        return FIDO_CBOR_ERR_TRUNCATED;
    }
    size_t start = ctx->pos;
    uint8_t b = ctx->buf[ctx->pos++];
    uint8_t mt = (uint8_t)(b >> 5);
    uint8_t ai = (uint8_t)(b & 0x1Fu);
    uint64_t value = 0u;
    size_t extra = 0u;

    /* Major type 6 (CBOR tags) is not part of the CTAP2 subset. */
    if (mt == 6u) {
        return FIDO_CBOR_ERR_INVALID;
    }

    if (ai < 24u) {
        value = ai;
    } else if (ai == 24u) {
        extra = 1u;
    } else if (ai == 25u) {
        extra = 2u;
    } else if (ai == 26u) {
        extra = 4u;
    } else if (ai == 27u) {
        extra = 8u;
    } else if (ai == 31u) {
        return FIDO_CBOR_ERR_INVALID; /* indefinite length/break */
    } else {
        return FIDO_CBOR_ERR_INVALID; /* reserved additional info */
    }
    if (mt == 7u && ai >= 24u) {
        /* Floats and one-byte simple values are not used by CTAP2. */
        return FIDO_CBOR_ERR_INVALID;
    }

    if (extra > 0u) {
        if (extra > ctx->len - ctx->pos) {
            return FIDO_CBOR_ERR_TRUNCATED;
        }
        for (size_t i = 0; i < extra; i++) {
            value = (value << 8) | ctx->buf[ctx->pos++];
        }
        /* Minimal-length encoding (CTAP2 canonical CBOR). */
        if (extra == 1u && value < 24u) {
            return FIDO_CBOR_ERR_NONCANONICAL;
        }
        if (extra == 2u && value <= 0xFFu) {
            return FIDO_CBOR_ERR_NONCANONICAL;
        }
        if (extra == 4u && value <= 0xFFFFu) {
            return FIDO_CBOR_ERR_NONCANONICAL;
        }
        if (extra == 8u && value <= 0xFFFFFFFFu) {
            return FIDO_CBOR_ERR_NONCANONICAL;
        }
    }

    if (mt == 7u) {
        if (value != 20u && value != 21u && value != 22u) {
            return FIDO_CBOR_ERR_INVALID;
        }
    }
    if (major != NULL) {
        *major = mt;
    }
    if (arg != NULL) {
        *arg = value;
    }
    if (header_len != NULL) {
        *header_len = ctx->pos - start;
    }
    return FIDO_CBOR_OK;
}

bool fido_cbor_utf8_valid(const uint8_t *buf, size_t len)
{
    if (buf == NULL && len > 0u) {
        return false;
    }
    size_t i = 0u;
    while (i < len) {
        uint8_t c = buf[i];
        if (c < 0x80u) {
            i++;
        } else if (c >= 0xC2u && c <= 0xDFu) {
            if (i + 1u >= len || (buf[i + 1u] & 0xC0u) != 0x80u) {
                return false;
            }
            i += 2u;
        } else if (c >= 0xE0u && c <= 0xEFu) {
            if (i + 2u >= len) {
                return false;
            }
            uint8_t c1 = buf[i + 1u];
            uint8_t c2 = buf[i + 2u];
            if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u) {
                return false;
            }
            if (c == 0xE0u && c1 < 0xA0u) {
                return false; /* overlong */
            }
            if (c == 0xEDu && c1 >= 0xA0u) {
                return false; /* UTF-16 surrogate */
            }
            i += 3u;
        } else if (c >= 0xF0u && c <= 0xF4u) {
            if (i + 3u >= len) {
                return false;
            }
            uint8_t c1 = buf[i + 1u];
            uint8_t c2 = buf[i + 2u];
            uint8_t c3 = buf[i + 3u];
            if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u ||
                (c3 & 0xC0u) != 0x80u) {
                return false;
            }
            if (c == 0xF0u && c1 < 0x90u) {
                return false; /* overlong */
            }
            if (c == 0xF4u && c1 >= 0x90u) {
                return false; /* > U+10FFFF */
            }
            i += 4u;
        } else {
            return false;
        }
    }
    return true;
}

static int count_item(cbor_validate_ctx_t *ctx)
{
    if (ctx->items >= FIDO_CBOR_MAX_ITEMS) {
        return FIDO_CBOR_ERR_LIMIT;
    }
    ctx->items++;
    return FIDO_CBOR_OK;
}

static int compare_key_bytes(const uint8_t *a, size_t alen, const uint8_t *b,
                             size_t blen)
{
    size_t n = alen < blen ? alen : blen;
    int cmp = n > 0u ? memcmp(a, b, n) : 0;
    if (cmp != 0) {
        return cmp;
    }
    if (alen < blen) {
        return -1;
    }
    if (alen > blen) {
        return 1;
    }
    return 0;
}

static int validate_value(cbor_validate_ctx_t *ctx, unsigned depth)
{
    if (count_item(ctx) != FIDO_CBOR_OK) {
        return FIDO_CBOR_ERR_LIMIT;
    }
    uint8_t major = 0u;
    uint64_t arg = 0u;
    int rc = validate_head(ctx, &major, &arg, NULL);
    if (rc != FIDO_CBOR_OK) {
        return rc;
    }
    if (major == 2u) {
        if (arg > ctx->len - ctx->pos) {
            return FIDO_CBOR_ERR_TRUNCATED;
        }
        ctx->pos += (size_t)arg;
        return FIDO_CBOR_OK;
    }
    if (major == 3u) {
        if (arg > ctx->len - ctx->pos) {
            return FIDO_CBOR_ERR_TRUNCATED;
        }
        if (!fido_cbor_utf8_valid(ctx->buf + ctx->pos, (size_t)arg)) {
            return FIDO_CBOR_ERR_UTF8;
        }
        ctx->pos += (size_t)arg;
        return FIDO_CBOR_OK;
    }
    if (major == 4u) {
        if (depth >= FIDO_CBOR_MAX_DEPTH) {
            return FIDO_CBOR_ERR_LIMIT;
        }
        if (arg > FIDO_CBOR_MAX_ITEMS) {
            return FIDO_CBOR_ERR_LIMIT;
        }
        if (arg > (uint64_t)(ctx->len - ctx->pos)) {
            return FIDO_CBOR_ERR_TRUNCATED;
        }
        for (uint64_t i = 0; i < arg; i++) {
            rc = validate_value(ctx, depth + 1u);
            if (rc != FIDO_CBOR_OK) {
                return rc;
            }
        }
        return FIDO_CBOR_OK;
    }
    if (major == 5u) {
        if (depth >= FIDO_CBOR_MAX_DEPTH) {
            return FIDO_CBOR_ERR_LIMIT;
        }
        if (arg > FIDO_CBOR_MAX_ITEMS) {
            return FIDO_CBOR_ERR_LIMIT;
        }
        if (arg > (uint64_t)(ctx->len - ctx->pos) / 2u) {
            return FIDO_CBOR_ERR_TRUNCATED;
        }
        size_t prev_start = 0u;
        size_t prev_len = 0u;
        bool have_prev = false;
        for (uint64_t i = 0; i < arg; i++) {
            size_t key_start = ctx->pos;
            uint8_t key_major = 0u;
            rc = validate_value(ctx, depth + 1u);
            if (rc != FIDO_CBOR_OK) {
                return rc;
            }
            size_t key_end = ctx->pos;
            size_t key_len = key_end - key_start;
            if (key_len == 0u) {
                return FIDO_CBOR_ERR_INVALID;
            }
            /* CTAP2 maps use scalar keys only (major 0..3), at most 64
             * encoded bytes, sorted by encoded bytewise lexicographic order. */
            key_major = (uint8_t)(ctx->buf[key_start] >> 5);
            if (key_major > 3u) {
                return FIDO_CBOR_ERR_INVALID;
            }
            if (key_len > FIDO_CBOR_MAX_KEY_BYTES) {
                return FIDO_CBOR_ERR_LIMIT;
            }
            if (have_prev) {
                int cmp = compare_key_bytes(ctx->buf + prev_start, prev_len,
                                            ctx->buf + key_start, key_len);
                if (cmp == 0) {
                    return FIDO_CBOR_ERR_DUPLICATE_KEY;
                }
                if (cmp > 0) {
                    return FIDO_CBOR_ERR_NONCANONICAL;
                }
            }
            prev_start = key_start;
            prev_len = key_len;
            have_prev = true;
            rc = validate_value(ctx, depth + 1u);
            if (rc != FIDO_CBOR_OK) {
                return rc;
            }
        }
        return FIDO_CBOR_OK;
    }
    return FIDO_CBOR_OK;
}

int fido_cbor_validate(const uint8_t *buf, size_t len)
{
    if (buf == NULL || len == 0u) {
        return FIDO_CBOR_ERR_INVALID;
    }
    if (len > FIDO_CBOR_MAX_BYTES) {
        return FIDO_CBOR_ERR_LIMIT;
    }
    cbor_validate_ctx_t ctx;
    ctx.buf = buf;
    ctx.len = len;
    ctx.pos = 0u;
    ctx.items = 0u;
    ctx.error = FIDO_CBOR_OK;
    int rc = validate_value(&ctx, 0u);
    if (rc != FIDO_CBOR_OK) {
        return rc;
    }
    if (ctx.pos != len) {
        return FIDO_CBOR_ERR_INVALID;
    }
    return FIDO_CBOR_OK;
}

void fido_cbor_reader_init(fido_cbor_reader_t *r, const uint8_t *buf,
                           size_t len)
{
    if (r == NULL) {
        return;
    }
    r->buf = buf;
    r->len = len;
    r->pos = 0u;
    r->error = FIDO_CBOR_OK;
}

size_t fido_cbor_reader_remaining(const fido_cbor_reader_t *r)
{
    if (r == NULL || r->pos > r->len) {
        return 0u;
    }
    return r->len - r->pos;
}

bool fido_cbor_reader_end(const fido_cbor_reader_t *r)
{
    return r == NULL || r->pos == r->len;
}

static int reader_head(fido_cbor_reader_t *r, bool consume, uint8_t *major,
                       uint64_t *arg, size_t *header_len, size_t *data_pos)
{
    if (r == NULL) {
        return FIDO_CBOR_ERR_INVALID;
    }
    if (r->error != FIDO_CBOR_OK) {
        return r->error;
    }
    if (r->pos >= r->len || r->buf == NULL) {
        r->error = FIDO_CBOR_ERR_TRUNCATED;
        return r->error;
    }
    cbor_validate_ctx_t ctx;
    ctx.buf = r->buf;
    ctx.len = r->len;
    ctx.pos = r->pos;
    ctx.items = 0u;
    ctx.error = FIDO_CBOR_OK;
    uint8_t mt = 0u;
    uint64_t value = 0u;
    size_t hlen = 0u;
    int rc = validate_head(&ctx, &mt, &value, &hlen);
    if (rc != FIDO_CBOR_OK) {
        r->error = rc;
        return rc;
    }
    if (major != NULL) {
        *major = mt;
    }
    if (arg != NULL) {
        *arg = value;
    }
    if (header_len != NULL) {
        *header_len = hlen;
    }
    if (data_pos != NULL) {
        *data_pos = ctx.pos;
    }
    if (consume) {
        r->pos = ctx.pos;
    }
    return FIDO_CBOR_OK;
}

int fido_cbor_peek_head(const fido_cbor_reader_t *r, uint8_t *major,
                        uint64_t *arg, size_t *header_len)
{
    if (r == NULL) {
        return FIDO_CBOR_ERR_INVALID;
    }
    fido_cbor_reader_t copy = *r;
    return reader_head(&copy, false, major, arg, header_len, NULL);
}

int fido_cbor_read_uint(fido_cbor_reader_t *r, uint64_t *out)
{
    if (out == NULL) {
        return FIDO_CBOR_ERR_INVALID;
    }
    uint8_t major = 0u;
    uint64_t value = 0u;
    int rc = reader_head(r, false, &major, &value, NULL, NULL);
    if (rc != FIDO_CBOR_OK) {
        return rc;
    }
    if (major != 0u) {
        r->error = FIDO_CBOR_ERR_TYPE;
        return r->error;
    }
    (void)reader_head(r, true, NULL, NULL, NULL, NULL);
    *out = value;
    return FIDO_CBOR_OK;
}

int fido_cbor_read_int64(fido_cbor_reader_t *r, int64_t *out)
{
    if (out == NULL) {
        return FIDO_CBOR_ERR_INVALID;
    }
    uint8_t major = 0u;
    uint64_t value = 0u;
    int rc = reader_head(r, false, &major, &value, NULL, NULL);
    if (rc != FIDO_CBOR_OK) {
        return rc;
    }
    if (major == 0u) {
        if (value > (uint64_t)INT64_MAX) {
            r->error = FIDO_CBOR_ERR_INVALID;
            return r->error;
        }
        (void)reader_head(r, true, NULL, NULL, NULL, NULL);
        *out = (int64_t)value;
        return FIDO_CBOR_OK;
    }
    if (major == 1u) {
        if (value > (uint64_t)INT64_MAX) {
            r->error = FIDO_CBOR_ERR_INVALID;
            return r->error;
        }
        (void)reader_head(r, true, NULL, NULL, NULL, NULL);
        *out = -1 - (int64_t)value;
        return FIDO_CBOR_OK;
    }
    r->error = FIDO_CBOR_ERR_TYPE;
    return r->error;
}

static int read_string(fido_cbor_reader_t *r, uint8_t want_major,
                       const uint8_t **out, size_t *out_len, bool validate)
{
    if (out == NULL || out_len == NULL) {
        return FIDO_CBOR_ERR_INVALID;
    }
    uint8_t major = 0u;
    uint64_t value = 0u;
    size_t data_pos = 0u;
    int rc = reader_head(r, false, &major, &value, NULL, &data_pos);
    if (rc != FIDO_CBOR_OK) {
        return rc;
    }
    if (major != want_major) {
        r->error = FIDO_CBOR_ERR_TYPE;
        return r->error;
    }
    if (value > r->len - data_pos) {
        r->error = FIDO_CBOR_ERR_TRUNCATED;
        return r->error;
    }
    if (validate &&
        !fido_cbor_utf8_valid(r->buf + data_pos, (size_t)value)) {
        r->error = FIDO_CBOR_ERR_UTF8;
        return r->error;
    }
    r->pos = data_pos + (size_t)value;
    *out = r->buf + data_pos;
    *out_len = (size_t)value;
    return FIDO_CBOR_OK;
}

int fido_cbor_read_bytes(fido_cbor_reader_t *r, const uint8_t **out,
                         size_t *out_len)
{
    return read_string(r, 2u, out, out_len, false);
}

int fido_cbor_read_text(fido_cbor_reader_t *r, const char **out,
                        size_t *out_len)
{
    const uint8_t *bytes = NULL;
    int rc = read_string(r, 3u, &bytes, out_len, true);
    if (rc == FIDO_CBOR_OK && out != NULL) {
        *out = (const char *)bytes;
    }
    return rc;
}

int fido_cbor_read_bool(fido_cbor_reader_t *r, bool *out)
{
    if (out == NULL) {
        return FIDO_CBOR_ERR_INVALID;
    }
    uint8_t major = 0u;
    uint64_t value = 0u;
    int rc = reader_head(r, false, &major, &value, NULL, NULL);
    if (rc != FIDO_CBOR_OK) {
        return rc;
    }
    if (major != 7u || (value != 20u && value != 21u)) {
        r->error = FIDO_CBOR_ERR_TYPE;
        return r->error;
    }
    (void)reader_head(r, true, NULL, NULL, NULL, NULL);
    *out = (value == 21u);
    return FIDO_CBOR_OK;
}

int fido_cbor_read_array_len(fido_cbor_reader_t *r, size_t *count)
{
    if (count == NULL) {
        return FIDO_CBOR_ERR_INVALID;
    }
    uint8_t major = 0u;
    uint64_t value = 0u;
    int rc = reader_head(r, false, &major, &value, NULL, NULL);
    if (rc != FIDO_CBOR_OK) {
        return rc;
    }
    if (major != 4u) {
        r->error = FIDO_CBOR_ERR_TYPE;
        return r->error;
    }
    if (value > (uint64_t)SIZE_MAX) {
        r->error = FIDO_CBOR_ERR_LIMIT;
        return r->error;
    }
    (void)reader_head(r, true, NULL, NULL, NULL, NULL);
    *count = (size_t)value;
    return FIDO_CBOR_OK;
}

int fido_cbor_read_map_len(fido_cbor_reader_t *r, size_t *count)
{
    if (count == NULL) {
        return FIDO_CBOR_ERR_INVALID;
    }
    uint8_t major = 0u;
    uint64_t value = 0u;
    int rc = reader_head(r, false, &major, &value, NULL, NULL);
    if (rc != FIDO_CBOR_OK) {
        return rc;
    }
    if (major != 5u) {
        r->error = FIDO_CBOR_ERR_TYPE;
        return r->error;
    }
    if (value > (uint64_t)SIZE_MAX) {
        r->error = FIDO_CBOR_ERR_LIMIT;
        return r->error;
    }
    (void)reader_head(r, true, NULL, NULL, NULL, NULL);
    *count = (size_t)value;
    return FIDO_CBOR_OK;
}

int fido_cbor_skip_item(fido_cbor_reader_t *r, uint8_t depth)
{
    if (r == NULL || depth > FIDO_CBOR_MAX_DEPTH) {
        return FIDO_CBOR_ERR_LIMIT;
    }
    uint8_t major = 0u;
    uint64_t value = 0u;
    size_t data_pos = 0u;
    int rc = reader_head(r, false, &major, &value, NULL, &data_pos);
    if (rc != FIDO_CBOR_OK) {
        return rc;
    }
    if (major == 2u || major == 3u) {
        if (value > r->len - data_pos) {
            r->error = FIDO_CBOR_ERR_TRUNCATED;
            return r->error;
        }
        if (major == 3u &&
            !fido_cbor_utf8_valid(r->buf + data_pos, (size_t)value)) {
            r->error = FIDO_CBOR_ERR_UTF8;
            return r->error;
        }
        r->pos = data_pos + (size_t)value;
        return FIDO_CBOR_OK;
    }
    if (major == 4u) {
        r->pos = data_pos;
        for (uint64_t i = 0; i < value; i++) {
            rc = fido_cbor_skip_item(r, (uint8_t)(depth + 1u));
            if (rc != FIDO_CBOR_OK) {
                return rc;
            }
        }
        return FIDO_CBOR_OK;
    }
    if (major == 5u) {
        r->pos = data_pos;
        for (uint64_t i = 0; i < value; i++) {
            rc = fido_cbor_skip_item(r, (uint8_t)(depth + 1u));
            if (rc != FIDO_CBOR_OK) {
                return rc;
            }
            rc = fido_cbor_skip_item(r, (uint8_t)(depth + 1u));
            if (rc != FIDO_CBOR_OK) {
                return rc;
            }
        }
        return FIDO_CBOR_OK;
    }
    r->pos = data_pos;
    return FIDO_CBOR_OK;
}

/* ------------------------------------------------------------------------- */
/* Encoder                                                                   */
/* ------------------------------------------------------------------------- */

void fido_cbor_writer_init(fido_cbor_writer_t *w, uint8_t *buf, size_t cap)
{
    if (w == NULL) {
        return;
    }
    memset(w, 0, sizeof(*w));
    w->buf = buf;
    w->cap = cap;
}

bool fido_cbor_writer_ok(const fido_cbor_writer_t *w)
{
    return w != NULL && w->error == FIDO_CBOR_OK;
}

int fido_cbor_writer_finish(const fido_cbor_writer_t *w, size_t *out_len)
{
    if (w == NULL || w->error != FIDO_CBOR_OK || w->depth != 0u ||
        !w->top_done || w->len > w->cap) {
        return FIDO_CBOR_ERR_INVALID;
    }
    if (out_len != NULL) {
        *out_len = w->len;
    }
    return FIDO_CBOR_OK;
}

static bool w_put(fido_cbor_writer_t *w, const uint8_t *data, size_t len)
{
    if (w == NULL || w->error != FIDO_CBOR_OK) {
        return false;
    }
    if (data == NULL && len > 0u) {
        w->error = FIDO_CBOR_ERR_INVALID;
        return false;
    }
    if (len > w->cap - w->len) {
        w->error = FIDO_CBOR_ERR_NO_BUFFER;
        return false;
    }
    if (len > 0u) {
        memcpy(w->buf + w->len, data, len);
        w->len += len;
    }
    return true;
}

static bool w_put_head(fido_cbor_writer_t *w, uint8_t major, uint64_t arg)
{
    uint8_t bytes[9];
    size_t n = 0u;
    bytes[0] = (uint8_t)((major << 5) & 0xFFu);
    if (arg < 24u) {
        bytes[0] = (uint8_t)(bytes[0] | arg);
        n = 1u;
    } else if (arg <= 0xFFu) {
        bytes[0] = (uint8_t)(bytes[0] | 24u);
        bytes[1] = (uint8_t)arg;
        n = 2u;
    } else if (arg <= 0xFFFFu) {
        bytes[0] = (uint8_t)(bytes[0] | 25u);
        bytes[1] = (uint8_t)(arg >> 8);
        bytes[2] = (uint8_t)arg;
        n = 3u;
    } else if (arg <= 0xFFFFFFFFu) {
        bytes[0] = (uint8_t)(bytes[0] | 26u);
        bytes[1] = (uint8_t)(arg >> 24);
        bytes[2] = (uint8_t)(arg >> 16);
        bytes[3] = (uint8_t)(arg >> 8);
        bytes[4] = (uint8_t)arg;
        n = 5u;
    } else {
        bytes[0] = (uint8_t)(bytes[0] | 27u);
        for (size_t i = 0; i < 8u; i++) {
            bytes[1u + i] = (uint8_t)(arg >> (56u - 8u * i));
        }
        n = 9u;
    }
    return w_put(w, bytes, n);
}

static int w_compare_key(const uint8_t *a, size_t alen, const uint8_t *b,
                         size_t blen)
{
    size_t n = alen < blen ? alen : blen;
    int cmp = n > 0u ? memcmp(a, b, n) : 0;
    if (cmp != 0) {
        return cmp;
    }
    if (alen < blen) {
        return -1;
    }
    if (alen > blen) {
        return 1;
    }
    return 0;
}

static bool w_prepare_scalar(fido_cbor_writer_t *w)
{
    if (w == NULL || w->error != FIDO_CBOR_OK) {
        return false;
    }
    if (w->depth == 0u) {
        if (w->top_done) {
            w->error = FIDO_CBOR_ERR_INVALID;
            return false;
        }
        return true;
    }
    fido_cbor_wframe_t *f = &w->frames[w->depth - 1u];
    if (f->remaining == 0u) {
        w->error = FIDO_CBOR_ERR_INVALID;
        return false;
    }
    return true;
}

static bool w_finish_scalar(fido_cbor_writer_t *w, size_t start)
{
    size_t end = w->len;
    if (w->depth == 0u) {
        w->top_done = true;
        return true;
    }
    fido_cbor_wframe_t *f = &w->frames[w->depth - 1u];
    if (f->major == 4u) {
        f->remaining--;
        return true;
    }
    if (f->expect_key) {
        size_t key_len = end - start;
        if (key_len == 0u || key_len > FIDO_CBOR_MAX_KEY_BYTES) {
            w->error = FIDO_CBOR_ERR_LIMIT;
            return false;
        }
        if (f->has_prev_key) {
            int cmp = w_compare_key(w->buf + f->prev_key_off,
                                    f->prev_key_len, w->buf + start, key_len);
            if (cmp >= 0) {
                w->error = (cmp == 0) ? FIDO_CBOR_ERR_DUPLICATE_KEY
                                      : FIDO_CBOR_ERR_NONCANONICAL;
                return false;
            }
        }
        f->prev_key_off = start;
        f->prev_key_len = key_len;
        f->has_prev_key = true;
        f->expect_key = false;
    } else {
        f->expect_key = true;
        f->remaining--;
    }
    return true;
}

static bool w_prepare_container(fido_cbor_writer_t *w)
{
    if (w == NULL || w->error != FIDO_CBOR_OK) {
        return false;
    }
    if (w->depth >= FIDO_CBOR_MAX_DEPTH) {
        w->error = FIDO_CBOR_ERR_LIMIT;
        return false;
    }
    if (w->depth == 0u) {
        if (w->top_done) {
            w->error = FIDO_CBOR_ERR_INVALID;
            return false;
        }
        return true;
    }
    fido_cbor_wframe_t *f = &w->frames[w->depth - 1u];
    if (f->remaining == 0u) {
        w->error = FIDO_CBOR_ERR_INVALID;
        return false;
    }
    if (f->major == 5u) {
        if (f->expect_key) {
            /* Maps/arrays are not valid map keys in CTAP2. */
            w->error = FIDO_CBOR_ERR_INVALID;
            return false;
        }
        f->expect_key = true;
        f->remaining--;
    } else {
        f->remaining--;
    }
    return true;
}

static int w_begin_container(fido_cbor_writer_t *w, uint8_t major, size_t count)
{
    if (!w_prepare_container(w)) {
        return w->error;
    }
    if (!w_put_head(w, major, (uint64_t)count)) {
        return w->error;
    }
    fido_cbor_wframe_t *f = &w->frames[w->depth];
    memset(f, 0, sizeof(*f));
    f->major = major;
    f->remaining = count;
    f->expect_key = (major == 5u);
    w->depth++;
    return FIDO_CBOR_OK;
}

static int w_end_container(fido_cbor_writer_t *w, uint8_t major)
{
    if (w == NULL || w->error != FIDO_CBOR_OK) {
        return w == NULL ? FIDO_CBOR_ERR_INVALID : w->error;
    }
    if (w->depth == 0u || w->frames[w->depth - 1u].major != major ||
        w->frames[w->depth - 1u].remaining != 0u) {
        w->error = FIDO_CBOR_ERR_INVALID;
        return w->error;
    }
    if (major == 5u && w->frames[w->depth - 1u].expect_key != true) {
        w->error = FIDO_CBOR_ERR_INVALID;
        return w->error;
    }
    w->depth--;
    if (w->depth == 0u) {
        w->top_done = true;
    }
    return FIDO_CBOR_OK;
}

int fido_cbor_write_uint(fido_cbor_writer_t *w, uint64_t value)
{
    if (!w_prepare_scalar(w)) {
        return w->error;
    }
    size_t start = w->len;
    if (!w_put_head(w, 0u, value)) {
        return w->error;
    }
    (void)w_finish_scalar(w, start);
    return w->error;
}

int fido_cbor_write_nint(fido_cbor_writer_t *w, uint64_t magnitude)
{
    if (!w_prepare_scalar(w)) {
        return w->error;
    }
    size_t start = w->len;
    if (!w_put_head(w, 1u, magnitude)) {
        return w->error;
    }
    (void)w_finish_scalar(w, start);
    return w->error;
}

int fido_cbor_write_int64(fido_cbor_writer_t *w, int64_t value)
{
    if (value >= 0) {
        return fido_cbor_write_uint(w, (uint64_t)value);
    }
    return fido_cbor_write_nint(w, (uint64_t)(-(value + 1)));
}

int fido_cbor_write_bytes(fido_cbor_writer_t *w, const uint8_t *data,
                          size_t len)
{
    if (!w_prepare_scalar(w)) {
        return w->error;
    }
    size_t start = w->len;
    if (!w_put_head(w, 2u, (uint64_t)len) || !w_put(w, data, len)) {
        return w->error;
    }
    (void)w_finish_scalar(w, start);
    return w->error;
}

int fido_cbor_write_text(fido_cbor_writer_t *w, const char *text, size_t len)
{
    if (len > 0u && text == NULL) {
        if (w != NULL) {
            w->error = FIDO_CBOR_ERR_INVALID;
        }
        return FIDO_CBOR_ERR_INVALID;
    }
    if (!fido_cbor_utf8_valid((const uint8_t *)text, len)) {
        if (w != NULL) {
            w->error = FIDO_CBOR_ERR_UTF8;
        }
        return FIDO_CBOR_ERR_UTF8;
    }
    if (!w_prepare_scalar(w)) {
        return w->error;
    }
    size_t start = w->len;
    if (!w_put_head(w, 3u, (uint64_t)len) ||
        !w_put(w, (const uint8_t *)text, len)) {
        return w->error;
    }
    (void)w_finish_scalar(w, start);
    return w->error;
}

static int w_write_simple(fido_cbor_writer_t *w, uint8_t value)
{
    if (!w_prepare_scalar(w)) {
        return w->error;
    }
    size_t start = w->len;
    if (!w_put(w, &value, 1u)) {
        return w->error;
    }
    (void)w_finish_scalar(w, start);
    return w->error;
}

int fido_cbor_write_bool(fido_cbor_writer_t *w, bool value)
{
    return w_write_simple(w, value ? 0xF5u : 0xF4u);
}

int fido_cbor_write_null(fido_cbor_writer_t *w)
{
    return w_write_simple(w, 0xF6u);
}

int fido_cbor_write_array(fido_cbor_writer_t *w, size_t count)
{
    return w_begin_container(w, 4u, count);
}

int fido_cbor_write_map(fido_cbor_writer_t *w, size_t count)
{
    return w_begin_container(w, 5u, count);
}

int fido_cbor_end_array(fido_cbor_writer_t *w)
{
    return w_end_container(w, 4u);
}

int fido_cbor_end_map(fido_cbor_writer_t *w)
{
    return w_end_container(w, 5u);
}
