/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pure, host-testable password manager policy and format helpers.
 */

#include "password_policy.h"

#include <string.h>

static const char pm_upper_chars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
static const char pm_lower_chars[] = "abcdefghijklmnopqrstuvwxyz";
static const char pm_digit_chars[] = "0123456789";
static const char pm_symbol_chars[] = "!@#$%^&*()-_=+[]{};:,.?/|~";

void pm_secure_zero(void *buf, size_t len)
{
    if (!buf || len == 0) {
        return;
    }
    volatile uint8_t *p = (volatile uint8_t *)buf;
    while (len-- > 0) {
        *p++ = 0;
    }
}

bool pm_is_printable_ascii(uint8_t c)
{
    return c >= 0x20u && c <= 0x7Eu;
}

bool pm_is_printable_nonspace(uint8_t c)
{
    return c >= 0x21u && c <= 0x7Eu;
}

bool pm_id_is_valid(uint8_t id)
{
    return id >= PM_ID_MIN && id <= PM_ID_MAX;
}

void pm_trim_name(const char *name, size_t len,
                  const char **trimmed, size_t *trimmed_len)
{
    if (trimmed) {
        *trimmed = name;
    }
    if (trimmed_len) {
        *trimmed_len = 0;
    }
    if (!name) {
        return;
    }
    size_t start = 0;
    size_t end = len;
    while (start < end && (uint8_t)name[start] == 0x20u) {
        start++;
    }
    while (end > start && (uint8_t)name[end - 1u] == 0x20u) {
        end--;
    }
    if (trimmed) {
        *trimmed = name + start;
    }
    if (trimmed_len) {
        *trimmed_len = end - start;
    }
}

static char pm_ascii_lower(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return (char)(c + ('a' - 'A'));
    }
    return c;
}

bool pm_name_canonical_equal(const char *a, size_t a_len,
                             const char *b, size_t b_len)
{
    if (!a || !b || a_len != b_len) {
        return false;
    }
    for (size_t i = 0; i < a_len; i++) {
        if (pm_ascii_lower(a[i]) != pm_ascii_lower(b[i])) {
            return false;
        }
    }
    return true;
}

bool pm_name_is_reserved(const char *name, size_t len)
{
    if (!name) {
        return false;
    }
    const char *trimmed = NULL;
    size_t trimmed_len = 0;
    pm_trim_name(name, len, &trimmed, &trimmed_len);
    static const char reserved[] = "meta";
    return pm_name_canonical_equal(trimmed, trimmed_len,
                                   reserved, sizeof(reserved) - 1u);
}

pm_status_t pm_validate_name(const char *name, size_t len)
{
    if (!name) {
        return PM_ERR_INVALID_ARG;
    }
    const char *trimmed = NULL;
    size_t trimmed_len = 0;
    pm_trim_name(name, len, &trimmed, &trimmed_len);
    if (trimmed_len < PM_NAME_MIN_LEN || trimmed_len > PM_NAME_MAX_LEN) {
        return PM_ERR_NAME;
    }
    for (size_t i = 0; i < trimmed_len; i++) {
        if (!pm_is_printable_ascii((uint8_t)trimmed[i])) {
            return PM_ERR_NAME;
        }
    }
    return PM_OK;
}

static bool pm_password_is_valid(const char *password, size_t len)
{
    if (!password) {
        return false;
    }
    if (len < PM_PASSWORD_MIN_LEN || len > PM_PASSWORD_MAX_LEN) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        if (!pm_is_printable_nonspace((uint8_t)password[i])) {
            return false;
        }
    }
    return true;
}

pm_status_t pm_validate_password(const char *password, size_t len)
{
    if (!password) {
        return PM_ERR_INVALID_ARG;
    }
    return pm_password_is_valid(password, len) ? PM_OK : PM_ERR_PASSWORD;
}

pm_status_t pm_validate_local_password(const char *password, size_t len)
{
    if (!password) {
        return PM_ERR_INVALID_ARG;
    }
    if (len < PM_LOCAL_MIN_LEN || len > PM_LOCAL_MAX_LEN) {
        return PM_ERR_LOCAL_PASSWORD;
    }
    for (size_t i = 0; i < len; i++) {
        if (!pm_is_printable_nonspace((uint8_t)password[i])) {
            return PM_ERR_LOCAL_PASSWORD;
        }
    }
    return PM_OK;
}

static uint8_t pm_rng_byte(pm_random_fn rng, void *ctx)
{
    uint8_t byte = 0;
    rng(ctx, &byte, 1);
    return byte;
}

static size_t pm_rand_below(pm_random_fn rng, void *ctx, size_t bound)
{
    if (bound <= 1u) {
        return 0;
    }
    uint32_t limit = 256u - (256u % (uint32_t)bound);
    for (int attempt = 0; attempt < 16; attempt++) {
        uint8_t byte = pm_rng_byte(rng, ctx);
        if ((uint32_t)byte < limit) {
            return (size_t)byte % bound;
        }
    }
    /* Deterministic fallback for a stuck RNG: never loop forever. */
    return (size_t)pm_rng_byte(rng, ctx) % bound;
}


pm_status_t pm_generate_password(char *out, size_t out_size, size_t length,
                                 uint8_t enabled_mask,
                                 pm_random_fn rng, void *rng_ctx)
{
    if (!out) {
        return PM_ERR_INVALID_ARG;
    }
    if (out_size > 0) {
        out[0] = '\0';
    }
    if (!rng) {
        return PM_ERR_INVALID_ARG;
    }
    if (length < PM_GEN_MIN_LEN || length > PM_GEN_MAX_LEN) {
        return PM_ERR_INVALID_ARG;
    }
    if (enabled_mask == 0u ||
        (((uint32_t)enabled_mask & ~(uint32_t)PM_CHARSET_ALL) != 0u)) {
        return PM_ERR_INVALID_ARG;
    }
    if (out_size <= length) {
        return PM_ERR_BUFFER_TOO_SMALL;
    }

    const char *groups[4] = {
        pm_upper_chars, pm_lower_chars, pm_digit_chars, pm_symbol_chars
    };
    const size_t group_lens[4] = {
        sizeof(pm_upper_chars) - 1u,
        sizeof(pm_lower_chars) - 1u,
        sizeof(pm_digit_chars) - 1u,
        sizeof(pm_symbol_chars) - 1u
    };
    const uint8_t group_bits[4] = {
        PM_CHARSET_UPPER, PM_CHARSET_LOWER, PM_CHARSET_DIGITS, PM_CHARSET_SYMBOLS
    };

    char all_chars[128];
    size_t all_len = 0;
    size_t pos = 0;

    /* Guarantee one character from every enabled class. */
    for (size_t g = 0; g < 4; g++) {
        if ((enabled_mask & group_bits[g]) == 0u) {
            continue;
        }
        size_t idx = pm_rand_below(rng, rng_ctx, group_lens[g]);
        out[pos++] = groups[g][idx];
        memcpy(&all_chars[all_len], groups[g], group_lens[g]);
        all_len += group_lens[g];
    }
    /* Fill remaining positions from the union of enabled classes. */
    for (; pos < length; pos++) {
        out[pos] = all_chars[pm_rand_below(rng, rng_ctx, all_len)];
    }
    for (size_t i = length - 1; i > 0; i--) {
        size_t j = pm_rand_below(rng, rng_ctx, i + 1);
        char tmp = out[i];
        out[i] = out[j];
        out[j] = tmp;
    }
    out[length] = '\0';
    pm_secure_zero(all_chars, sizeof(all_chars));
    return PM_OK;
}

pm_status_t pm_find_free_id(const uint8_t *presence, size_t presence_len, uint8_t *out_id)
{
    if (!presence || !out_id || presence_len < (size_t)PM_ID_MAX + 1u) {
        return PM_ERR_INVALID_ARG;
    }
    for (uint8_t id = PM_ID_MIN; id <= PM_ID_MAX; id++) {
        if (presence[id] == 0) {
            *out_id = id;
            return PM_OK;
        }
    }
    return PM_ERR_FULL;
}

static void pm_put_u32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint32_t pm_get_u32le(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void pm_meta_write_header(const pm_meta_fields_t *fields,
                                 uint8_t out[PM_META_HEADER_LEN])
{
    out[0] = (uint8_t)PM_META_MAGIC_0;
    out[1] = (uint8_t)PM_META_MAGIC_1;
    out[2] = (uint8_t)PM_META_FORMAT_VERSION;
    out[3] = 0;
    pm_put_u32le(&out[4], fields->iterations);
    memcpy(&out[PM_META_SALT_OFFSET], fields->salt, PM_SALT_LEN);
}

void pm_meta_build_blob(const pm_meta_fields_t *fields, uint8_t out[PM_META_BLOB_LEN])
{
    if (!fields || !out) {
        return;
    }
    pm_meta_write_header(fields, out);
    memcpy(&out[PM_META_NONCE_OFFSET], fields->nonce, PM_NONCE_LEN);
    memcpy(&out[PM_META_KEY_OFFSET], fields->wrapped_key, PM_KEY_LEN);
    memcpy(&out[PM_META_TAG_OFFSET], fields->tag, PM_TAG_LEN);
}

void pm_meta_make_aad(const pm_meta_fields_t *fields, uint8_t out[PM_META_HEADER_LEN])
{
    if (!fields || !out) {
        return;
    }
    pm_meta_write_header(fields, out);
}

pm_status_t pm_meta_parse_blob(const uint8_t *blob, size_t len, pm_meta_fields_t *out)
{
    if (!blob || !out) {
        return PM_ERR_INVALID_ARG;
    }
    if (len != PM_META_BLOB_LEN) {
        return PM_ERR_CORRUPT;
    }
    if (blob[0] != (uint8_t)PM_META_MAGIC_0 ||
        blob[1] != (uint8_t)PM_META_MAGIC_1 ||
        blob[2] != (uint8_t)PM_META_FORMAT_VERSION ||
        blob[3] != 0) {
        return PM_ERR_CORRUPT;
    }
    uint32_t iterations = pm_get_u32le(&blob[4]);
    if (iterations < PM_ITERATIONS_MIN || iterations > PM_ITERATIONS_MAX) {
        return PM_ERR_CORRUPT;
    }
    memset(out, 0, sizeof(*out));
    out->iterations = iterations;
    memcpy(out->salt, &blob[PM_META_SALT_OFFSET], PM_SALT_LEN);
    memcpy(out->nonce, &blob[PM_META_NONCE_OFFSET], PM_NONCE_LEN);
    memcpy(out->wrapped_key, &blob[PM_META_KEY_OFFSET], PM_KEY_LEN);
    memcpy(out->tag, &blob[PM_META_TAG_OFFSET], PM_TAG_LEN);
    return PM_OK;
}

pm_status_t pm_record_make_aad(uint8_t id, const char *name, size_t name_len,
                               uint8_t out[PM_RECORD_AAD_MAX_LEN], size_t *out_len)
{
    if (!out || !out_len) {
        return PM_ERR_INVALID_ARG;
    }
    *out_len = 0;
    if (!pm_id_is_valid(id)) {
        return PM_ERR_INVALID_ARG;
    }
    pm_status_t st = pm_validate_name(name, name_len);
    if (st != PM_OK) {
        return st;
    }
    if (name_len == 0 || name[0] == ' ' || name[name_len - 1u] == ' ') {
        return PM_ERR_NAME;
    }
    size_t header_len = PM_RECORD_HEADER_LEN(name_len);
    out[0] = (uint8_t)PM_RECORD_MAGIC_0;
    out[1] = (uint8_t)PM_RECORD_MAGIC_1;
    out[2] = (uint8_t)PM_RECORD_FORMAT_VERSION;
    out[3] = id;
    out[4] = (uint8_t)name_len;
    memcpy(&out[PM_RECORD_NAME_OFFSET], name, name_len);
    *out_len = header_len;
    return PM_OK;
}

pm_status_t pm_record_build_blob(uint8_t id,
                                 const char *name, size_t name_len,
                                 const uint8_t nonce[PM_NONCE_LEN],
                                 const uint8_t *ciphertext, size_t ciphertext_len,
                                 const uint8_t tag[PM_TAG_LEN],
                                 uint8_t *out_blob, size_t out_cap, size_t *out_len)
{
    if (!name || !nonce || !ciphertext || !tag || !out_blob || !out_len) {
        return PM_ERR_INVALID_ARG;
    }
    *out_len = 0;
    if (ciphertext_len < PM_RECORD_PASSWORD_MIN || ciphertext_len > PM_RECORD_PASSWORD_MAX) {
        return PM_ERR_INVALID_ARG;
    }
    uint8_t aad[PM_RECORD_AAD_MAX_LEN];
    size_t header_len = 0;
    pm_status_t st = pm_record_make_aad(id, name, name_len, aad, &header_len);
    if (st != PM_OK) {
        return st;
    }
    size_t total = header_len + PM_NONCE_LEN + ciphertext_len + PM_TAG_LEN;
    if (out_cap < total) {
        return PM_ERR_BUFFER_TOO_SMALL;
    }
    memcpy(out_blob, aad, header_len);
    size_t nonce_offset = header_len;
    size_t cipher_offset = nonce_offset + PM_NONCE_LEN;
    memcpy(&out_blob[nonce_offset], nonce, PM_NONCE_LEN);
    memcpy(&out_blob[cipher_offset], ciphertext, ciphertext_len);
    memcpy(&out_blob[cipher_offset + ciphertext_len], tag, PM_TAG_LEN);
    *out_len = total;
    return PM_OK;
}

pm_status_t pm_record_parse_blob(const uint8_t *blob, size_t len, uint8_t expected_id,
                                 pm_record_info_t *out)
{
    if (!blob || !out) {
        return PM_ERR_INVALID_ARG;
    }
    if (len < PM_RECORD_BLOB_MIN || len > PM_RECORD_BLOB_MAX) {
        return PM_ERR_CORRUPT;
    }
    if (blob[0] != (uint8_t)PM_RECORD_MAGIC_0 ||
        blob[1] != (uint8_t)PM_RECORD_MAGIC_1 ||
        blob[2] != (uint8_t)PM_RECORD_FORMAT_VERSION) {
        return PM_ERR_CORRUPT;
    }
    uint8_t id = blob[3];
    if (!pm_id_is_valid(id)) {
        return PM_ERR_CORRUPT;
    }
    if (expected_id != 0 && id != expected_id) {
        return PM_ERR_CORRUPT;
    }
    size_t name_len = blob[4];
    if (name_len < PM_NAME_MIN_LEN || name_len > PM_NAME_MAX_LEN) {
        return PM_ERR_CORRUPT;
    }
    size_t header_len = PM_RECORD_HEADER_LEN(name_len);
    size_t minimum_len = header_len + PM_NONCE_LEN + PM_RECORD_PASSWORD_MIN + PM_TAG_LEN;
    size_t maximum_len = header_len + PM_NONCE_LEN + PM_RECORD_PASSWORD_MAX + PM_TAG_LEN;
    if (len < minimum_len || len > maximum_len) {
        return PM_ERR_CORRUPT;
    }
    const char *name = (const char *)&blob[PM_RECORD_NAME_OFFSET];
    if (pm_validate_name(name, name_len) != PM_OK ||
        name[0] == ' ' || name[name_len - 1u] == ' ') {
        return PM_ERR_CORRUPT;
    }
    size_t ciphertext_len = len - header_len - PM_NONCE_LEN - PM_TAG_LEN;
    if (ciphertext_len < PM_RECORD_PASSWORD_MIN || ciphertext_len > PM_RECORD_PASSWORD_MAX) {
        return PM_ERR_CORRUPT;
    }
    memset(out, 0, sizeof(*out));
    out->id = id;
    memcpy(out->name, name, name_len);
    out->name[name_len] = '\0';
    out->name_len = name_len;
    out->header_len = header_len;
    memcpy(out->nonce, &blob[header_len], PM_NONCE_LEN);
    out->ciphertext_offset = header_len + PM_NONCE_LEN;
    out->ciphertext_len = ciphertext_len;
    memcpy(out->tag, &blob[out->ciphertext_offset + ciphertext_len], PM_TAG_LEN);
    return PM_OK;
}

void pm_output_job_init(pm_output_job_t *job)
{
    if (!job) {
        return;
    }
    pm_secure_zero(job, sizeof(*job));
    job->state = PM_OUTPUT_IDLE;
    job->result = PM_ERR_OUTPUT;
}

bool pm_output_job_is_typing(const pm_output_job_t *job)
{
    return job && job->state == PM_OUTPUT_TYPING;
}

static pm_status_t pm_output_job_copy_password(pm_output_job_t *job,
                                               const char *password, size_t password_len)
{
    pm_secure_zero(job->password, sizeof(job->password));
    job->password_len = 0;
    memcpy(job->password, password, password_len);
    job->password[password_len] = '\0';
    job->password_len = password_len;
    job->result = PM_ERR_OUTPUT;
    job->state = PM_OUTPUT_TYPING;
    return PM_OK;
}

pm_status_t pm_output_job_try_start(pm_output_job_t *job,
                                    const char *password, size_t password_len,
                                    bool callbacks_available, bool target_ready)
{
    if (!job || !password) {
        return PM_ERR_INVALID_ARG;
    }
    pm_status_t st = pm_validate_password(password, password_len);
    if (st != PM_OK) {
        return st;
    }
    if (job->state == PM_OUTPUT_TYPING) {
        return PM_ERR_BUSY;
    }
    if (!callbacks_available || !target_ready) {
        return PM_ERR_OUTPUT;
    }
    return pm_output_job_copy_password(job, password, password_len);
}

bool pm_output_job_take_payload(pm_output_job_t *job,
                                char *out_password, size_t out_cap,
                                size_t *out_len)
{
    if (!job || !out_password || !out_len) {
        return false;
    }
    *out_len = 0;
    if (job->state != PM_OUTPUT_TYPING ||
        job->password_len < PM_PASSWORD_MIN_LEN ||
        job->password_len > PM_PASSWORD_MAX_LEN ||
        out_cap < job->password_len + 1u) {
        return false;
    }
    size_t password_len = job->password_len;
    memcpy(out_password, job->password, password_len);
    out_password[password_len] = '\0';
    *out_len = password_len;
    pm_secure_zero(job->password, sizeof(job->password));
    job->password_len = 0;
    return true;
}

bool pm_output_job_complete(pm_output_job_t *job, pm_status_t result)
{
    if (!job || job->state != PM_OUTPUT_TYPING) {
        return false;
    }
    pm_secure_zero(job->password, sizeof(job->password));
    job->password_len = 0;
    job->result = (result == PM_OK) ? PM_OK : result;
    job->state = (result == PM_OK) ? PM_OUTPUT_SUCCESS : PM_OUTPUT_FAILED;
    return true;
}

void pm_lockout_init(pm_lockout_t *state)
{
    if (!state) {
        return;
    }
    memset(state, 0, sizeof(*state));
}

bool pm_lockout_can_attempt(pm_lockout_t *state, uint64_t now_ms)
{
    if (!state) {
        return false;
    }
    if (!state->locked) {
        return true;
    }
    if (now_ms >= state->locked_until_ms) {
        state->locked = false;
        state->locked_until_ms = 0;
        return true;
    }
    return false;
}

static uint32_t pm_lockout_duration_s(uint32_t failures)
{
    if (failures < PM_LOCKOUT_THRESHOLD) {
        return 0;
    }
    uint32_t exponent = failures - PM_LOCKOUT_THRESHOLD;
    uint32_t duration = PM_LOCKOUT_BASE_S;
    while (exponent > 0 && duration < PM_LOCKOUT_MAX_S) {
        if (duration > PM_LOCKOUT_MAX_S / 2u) {
            duration = PM_LOCKOUT_MAX_S;
            break;
        }
        duration *= 2u;
        exponent--;
    }
    if (duration > PM_LOCKOUT_MAX_S) {
        duration = PM_LOCKOUT_MAX_S;
    }
    return duration;
}

uint32_t pm_lockout_record_failure(pm_lockout_t *state, uint64_t now_ms)
{
    if (!state) {
        return 0;
    }
    if (state->consecutive_failures < 1000000u) {
        state->consecutive_failures++;
    }
    uint32_t duration = pm_lockout_duration_s(state->consecutive_failures);
    if (duration > 0) {
        state->locked = true;
        state->locked_until_ms = now_ms + (uint64_t)duration * 1000u;
    }
    return duration;
}

uint32_t pm_lockout_remaining_s(const pm_lockout_t *state, uint64_t now_ms)
{
    if (!state || !state->locked) {
        return 0;
    }
    if (now_ms >= state->locked_until_ms) {
        return 0;
    }
    uint64_t remaining_ms = state->locked_until_ms - now_ms;
    uint64_t remaining_s = (remaining_ms + 999u) / 1000u;
    if (remaining_s > PM_LOCKOUT_MAX_S) {
        remaining_s = PM_LOCKOUT_MAX_S;
    }
    return (uint32_t)remaining_s;
}

void pm_lockout_record_success(pm_lockout_t *state)
{
    if (!state) {
        return;
    }
    memset(state, 0, sizeof(*state));
}
