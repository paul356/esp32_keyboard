/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Strict definite-length CTAP2 canonical CBOR codec (pure C, host-testable).
 *
 * Supported major types: 0 unsigned, 1 negative, 2 byte string, 3 text
 * string (validated UTF-8), 4 array, 5 map, plus true/false/null simple
 * values. Indefinite lengths, major type 6 tags, floats and all other
 * simple values are rejected. Integers and lengths must use the shortest
 * encoding; map keys must be scalar (major 0..3), at most 64 encoded bytes,
 * unique and sorted in CTAP2 canonical order (bytewise lexicographic
 * comparison of their canonical encoded bytes; for these scalar keys this
 * is major-type/length/lexical order).
 */

#ifndef FIDO_CTAP2_CBOR_H
#define FIDO_CTAP2_CBOR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* CTAP2 limits (CTAP 2.x section 6/8). */
#define FIDO_CBOR_MAX_BYTES 7609u
#define FIDO_CBOR_MAX_DEPTH 4u
#define FIDO_CBOR_MAX_ITEMS 256u
#define FIDO_CBOR_MAX_KEY_BYTES 64u

typedef enum {
    FIDO_CBOR_OK = 0,
    FIDO_CBOR_ERR_INVALID = -1,
    FIDO_CBOR_ERR_TRUNCATED = -2,
    FIDO_CBOR_ERR_TYPE = -3,
    FIDO_CBOR_ERR_NONCANONICAL = -4,
    FIDO_CBOR_ERR_DUPLICATE_KEY = -5,
    FIDO_CBOR_ERR_LIMIT = -6,
    FIDO_CBOR_ERR_UTF8 = -7,
    FIDO_CBOR_ERR_NO_BUFFER = -8,
} fido_cbor_err_t;

/* Validate an entire message: canonical integers/lengths, depth <= 4,
 * item count <= 256, input bytes <= 7609, no tags/floats/indefinite items,
 * valid UTF-8 text, unique canonically sorted map keys. */
int fido_cbor_validate(const uint8_t *buf, size_t len);

/* Validate UTF-8 (rejects overlongs, surrogates and > U+10FFFF). */
bool fido_cbor_utf8_valid(const uint8_t *buf, size_t len);

typedef struct {
    const uint8_t *buf;
    size_t len;
    size_t pos;
    int error;
} fido_cbor_reader_t;

void fido_cbor_reader_init(fido_cbor_reader_t *r, const uint8_t *buf,
                           size_t len);
size_t fido_cbor_reader_remaining(const fido_cbor_reader_t *r);
bool fido_cbor_reader_end(const fido_cbor_reader_t *r);

/* Peek the next item header without consuming it. */
int fido_cbor_peek_head(const fido_cbor_reader_t *r, uint8_t *major,
                        uint64_t *arg, size_t *header_len);

int fido_cbor_read_uint(fido_cbor_reader_t *r, uint64_t *out);
int fido_cbor_read_int64(fido_cbor_reader_t *r, int64_t *out);
int fido_cbor_read_bytes(fido_cbor_reader_t *r, const uint8_t **out,
                         size_t *out_len);
int fido_cbor_read_text(fido_cbor_reader_t *r, const char **out,
                        size_t *out_len);
int fido_cbor_read_bool(fido_cbor_reader_t *r, bool *out);
int fido_cbor_read_array_len(fido_cbor_reader_t *r, size_t *count);
int fido_cbor_read_map_len(fido_cbor_reader_t *r, size_t *count);
int fido_cbor_skip_item(fido_cbor_reader_t *r, uint8_t depth);

typedef struct {
    uint8_t major; /* 4 array, 5 map */
    size_t remaining;
    bool expect_key;
    bool has_prev_key;
    size_t prev_key_off;
    size_t prev_key_len;
} fido_cbor_wframe_t;

typedef struct {
    uint8_t *buf;
    size_t cap;
    size_t len;
    int error;
    uint8_t depth;
    bool top_done;
    fido_cbor_wframe_t frames[FIDO_CBOR_MAX_DEPTH];
} fido_cbor_writer_t;

void fido_cbor_writer_init(fido_cbor_writer_t *w, uint8_t *buf, size_t cap);
bool fido_cbor_writer_ok(const fido_cbor_writer_t *w);
int fido_cbor_writer_finish(const fido_cbor_writer_t *w, size_t *out_len);

int fido_cbor_write_uint(fido_cbor_writer_t *w, uint64_t value);
/* Write major-type 1 integer whose value is -1 - magnitude. */
int fido_cbor_write_nint(fido_cbor_writer_t *w, uint64_t magnitude);
int fido_cbor_write_int64(fido_cbor_writer_t *w, int64_t value);
int fido_cbor_write_bytes(fido_cbor_writer_t *w, const uint8_t *data,
                          size_t len);
int fido_cbor_write_text(fido_cbor_writer_t *w, const char *text, size_t len);
int fido_cbor_write_bool(fido_cbor_writer_t *w, bool value);
int fido_cbor_write_null(fido_cbor_writer_t *w);
int fido_cbor_write_array(fido_cbor_writer_t *w, size_t count);
int fido_cbor_write_map(fido_cbor_writer_t *w, size_t count);
int fido_cbor_end_array(fido_cbor_writer_t *w);
int fido_cbor_end_map(fido_cbor_writer_t *w);

#ifdef __cplusplus
}
#endif

#endif
