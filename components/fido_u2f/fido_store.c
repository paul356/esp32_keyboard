/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "fido_store.h"

#include <stdlib.h>
#include <string.h>

_Static_assert(FIDO_META_SIZE == 44u, "meta blob layout must be 44 bytes");
_Static_assert(FIDO_CTR_SIZE == 12u, "ctr blob layout must be 12 bytes");
_Static_assert(FIDO_ATT_KEY_SIZE == 64u, "att_key blob must be 64 bytes");

#define META_OFF_MAGIC 0u
#define META_OFF_VERSION 4u
#define META_OFF_FLAGS 5u
#define META_OFF_HANDLE_VER 6u
#define META_OFF_ATT_VER 7u
#define META_OFF_MASTER 8u
#define META_OFF_CRC 40u

#define CTR_OFF_MAGIC 0u
#define CTR_OFF_VERSION 4u
#define CTR_OFF_RESERVED 5u
#define CTR_OFF_BOUND 8u

static uint32_t crc32_calc(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            uint32_t mask = (uint32_t)-(int32_t)(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

static uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void write_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void encode_meta(uint8_t buf[FIDO_META_SIZE], const uint8_t master[32],
                        bool initialized, bool enabled)
{
    memset(buf, 0, FIDO_META_SIZE);
    buf[META_OFF_MAGIC + 0] = FIDO_META_MAGIC_0;
    buf[META_OFF_MAGIC + 1] = FIDO_META_MAGIC_1;
    buf[META_OFF_MAGIC + 2] = FIDO_META_MAGIC_2;
    buf[META_OFF_MAGIC + 3] = FIDO_META_MAGIC_3;
    buf[META_OFF_VERSION] = FIDO_META_VERSION;
    uint8_t flags = 0u;
    if (initialized) {
        flags |= FIDO_META_FLAG_INITIALIZED;
    }
    if (enabled) {
        flags |= FIDO_META_FLAG_ENABLED;
    }
    buf[META_OFF_FLAGS] = flags;
    buf[META_OFF_HANDLE_VER] = FIDO_META_HANDLE_VERSION;
    buf[META_OFF_ATT_VER] = FIDO_META_ATTEST_VERSION;
    memcpy(buf + META_OFF_MASTER, master, 32u);
    uint32_t crc = crc32_calc(buf, META_OFF_CRC);
    write_le32(buf + META_OFF_CRC, crc);
}

/* Returns FIDO_OK when the blob is structurally valid. */
static int decode_meta(const uint8_t buf[FIDO_META_SIZE], size_t len,
                       bool *initialized, bool *enabled,
                       uint8_t master[32])
{
    if (len != FIDO_META_SIZE) {
        return FIDO_ERR_CORRUPT;
    }
    if (buf[META_OFF_MAGIC + 0] != FIDO_META_MAGIC_0 ||
        buf[META_OFF_MAGIC + 1] != FIDO_META_MAGIC_1 ||
        buf[META_OFF_MAGIC + 2] != FIDO_META_MAGIC_2 ||
        buf[META_OFF_MAGIC + 3] != FIDO_META_MAGIC_3) {
        return FIDO_ERR_CORRUPT;
    }
    if (buf[META_OFF_VERSION] != FIDO_META_VERSION ||
        buf[META_OFF_HANDLE_VER] != FIDO_META_HANDLE_VERSION ||
        buf[META_OFF_ATT_VER] != FIDO_META_ATTEST_VERSION) {
        return FIDO_ERR_CORRUPT;
    }
    if ((buf[META_OFF_FLAGS] &
         (uint8_t)~(FIDO_META_FLAG_INITIALIZED | FIDO_META_FLAG_ENABLED)) !=
        0u) {
        return FIDO_ERR_CORRUPT;
    }
    uint32_t expect = read_le32(buf + META_OFF_CRC);
    uint32_t actual = crc32_calc(buf, META_OFF_CRC);
    if (expect != actual) {
        return FIDO_ERR_CORRUPT;
    }
    *initialized = (buf[META_OFF_FLAGS] & FIDO_META_FLAG_INITIALIZED) != 0u;
    *enabled = (buf[META_OFF_FLAGS] & FIDO_META_FLAG_ENABLED) != 0u;
    memcpy(master, buf + META_OFF_MASTER, 32u);
    return FIDO_OK;
}

static void encode_ctr(uint8_t buf[FIDO_CTR_SIZE], uint32_t bound)
{
    memset(buf, 0, FIDO_CTR_SIZE);
    buf[CTR_OFF_MAGIC + 0] = FIDO_CTR_MAGIC_0;
    buf[CTR_OFF_MAGIC + 1] = FIDO_CTR_MAGIC_1;
    buf[CTR_OFF_MAGIC + 2] = FIDO_CTR_MAGIC_2;
    buf[CTR_OFF_MAGIC + 3] = FIDO_CTR_MAGIC_3;
    buf[CTR_OFF_VERSION] = FIDO_CTR_VERSION;
    write_le32(buf + CTR_OFF_BOUND, bound);
}

static int decode_ctr(const uint8_t buf[FIDO_CTR_SIZE], size_t len,
                      uint32_t *bound)
{
    if (len != FIDO_CTR_SIZE) {
        return FIDO_ERR_CORRUPT;
    }
    if (buf[CTR_OFF_MAGIC + 0] != FIDO_CTR_MAGIC_0 ||
        buf[CTR_OFF_MAGIC + 1] != FIDO_CTR_MAGIC_1 ||
        buf[CTR_OFF_MAGIC + 2] != FIDO_CTR_MAGIC_2 ||
        buf[CTR_OFF_MAGIC + 3] != FIDO_CTR_MAGIC_3 ||
        buf[CTR_OFF_VERSION] != FIDO_CTR_VERSION ||
        buf[CTR_OFF_RESERVED + 0] != 0u ||
        buf[CTR_OFF_RESERVED + 1] != 0u ||
        buf[CTR_OFF_RESERVED + 2] != 0u) {
        return FIDO_ERR_CORRUPT;
    }
    uint32_t value = read_le32(buf + CTR_OFF_BOUND);
    if (!fido_counter_valid_bound(value)) {
        return FIDO_ERR_CORRUPT;
    }
    *bound = value;
    return FIDO_OK;
}

void fido_store_clear(fido_store_t *store)
{
    if (store == NULL) {
        return;
    }
    const fido_store_ops_t *ops = store->ops;
    fido_rng_t rng = store->rng;
    fido_zeroize(store->master_key, sizeof(store->master_key));
    fido_zeroize(store->att_key, sizeof(store->att_key));
    fido_zeroize(store->att_cert, sizeof(store->att_cert));
    fido_zeroize(&store->counter, sizeof(store->counter));
    store->storage_ok = false;
    store->initialized = false;
    store->enabled = false;
    store->att_cert_len = 0u;
    memset(&store->counter, 0, sizeof(store->counter));
    store->ops = ops;
    store->rng = rng;
}

static int store_write_commit(fido_store_t *store, const char *key,
                              const uint8_t *data, size_t len)
{
    int rc = store->ops->set_blob(store->ops->ctx, key, data, len);
    if (rc != FIDO_OK) {
        return rc;
    }
    return store->ops->commit(store->ops->ctx);
}

/* Heap scratch keeps ~800 bytes of key/certificate working state off the
 * calling task stack; zeroized before free on every exit path. */
typedef struct {
    uint8_t master[32];
    uint8_t att_key[FIDO_ATT_KEY_SIZE];
    uint8_t cert[FIDO_ATT_CERT_MAX];
    uint16_t cert_len;
    uint8_t ctr[FIDO_CTR_SIZE];
    uint8_t meta[FIDO_META_SIZE];
} store_scratch_t;

static int first_init(fido_store_t *store)
{
    store_scratch_t *scratch =
        (store_scratch_t *)calloc(1u, sizeof(*scratch));
    if (scratch == NULL) {
        return FIDO_ERR_CRYPTO;
    }
    int rc = fido_rng_bytes(&store->rng, scratch->master,
                            sizeof(scratch->master));
    if (rc == FIDO_OK) {
        rc = fido_attest_create_identity(
            scratch->master, &store->rng, scratch->att_key, scratch->cert,
            &scratch->cert_len);
    }
    if (rc == FIDO_OK) {
        encode_ctr(scratch->ctr, FIDO_CTR_WINDOW);
        /* Atomic first-init ordering: att_key, att_cert, initial ctr (each
         * committed), then meta initialized last. */
        rc = store_write_commit(store, FIDO_NVS_KEY_ATT_KEY,
                                scratch->att_key, sizeof(scratch->att_key));
        if (rc == FIDO_OK) {
            rc = store_write_commit(store, FIDO_NVS_KEY_ATT_CERT,
                                    scratch->cert, scratch->cert_len);
        }
        if (rc == FIDO_OK) {
            rc = store_write_commit(store, FIDO_NVS_KEY_CTR, scratch->ctr,
                                    sizeof(scratch->ctr));
        }
        if (rc == FIDO_OK) {
            encode_meta(scratch->meta, scratch->master, true, true);
            rc = store_write_commit(store, FIDO_NVS_KEY_META,
                                    scratch->meta, sizeof(scratch->meta));
        }
    }

    if (rc == FIDO_OK) {
        memcpy(store->master_key, scratch->master,
               sizeof(store->master_key));
        memcpy(store->att_key, scratch->att_key, sizeof(store->att_key));
        memcpy(store->att_cert, scratch->cert, scratch->cert_len);
        store->att_cert_len = scratch->cert_len;
        fido_counter_init_first(&store->counter, FIDO_CTR_WINDOW);
        store->enabled = true;
        store->initialized = true;
        store->storage_ok = true;
    } else {
        store->storage_ok = false;
        store->initialized = false;
    }

    fido_zeroize(scratch, sizeof(*scratch));
    free(scratch);
    return rc;
}

int fido_store_init(fido_store_t *store, const fido_store_ops_t *ops,
                    const fido_rng_t *rng)
{
    if (store == NULL || ops == NULL || rng == NULL || rng->fn == NULL ||
        ops->get_blob == NULL || ops->set_blob == NULL ||
        ops->erase_all == NULL || ops->commit == NULL) {
        return FIDO_ERR_INVALID_ARG;
    }
    store_scratch_t *scratch =
        (store_scratch_t *)calloc(1u, sizeof(*scratch));
    if (scratch == NULL) {
        return FIDO_ERR_CRYPTO;
    }
    fido_store_clear(store);
    store->ops = ops;
    store->rng = *rng;

    size_t meta_len = 0u;
    int rc = ops->get_blob(ops->ctx, FIDO_NVS_KEY_META, scratch->meta,
                           sizeof(scratch->meta), &meta_len);
    if (rc == FIDO_ERR_NOT_FOUND) {
        rc = first_init(store);
        goto out;
    }
    if (rc != FIDO_OK) {
        store->storage_ok = false;
        goto out;
    }

    bool initialized = false;
    bool enabled = false;
    rc = decode_meta(scratch->meta, meta_len, &initialized, &enabled,
                     scratch->master);
    if (rc != FIDO_OK) {
        store->storage_ok = false;
        goto out;
    }
    if (!initialized) {
        /* Valid but uninitialized meta (e.g. interrupted provisioning):
         * overwrite orphaned blobs with a fresh identity. */
        rc = first_init(store);
        goto out;
    }

    /* Metadata is initialized: every companion blob must exist and validate;
     * never silently regenerate an attestation identity. */
    store->enabled = enabled;
    size_t ctr_len = 0u;
    rc = ops->get_blob(ops->ctx, FIDO_NVS_KEY_CTR, scratch->ctr,
                       sizeof(scratch->ctr), &ctr_len);
    uint32_t bound = 0u;
    if (rc == FIDO_OK) {
        rc = decode_ctr(scratch->ctr, ctr_len, &bound);
    }
    if (rc != FIDO_OK) {
        store->storage_ok = false;
        goto out;
    }

    size_t att_key_len = 0u;
    rc = ops->get_blob(ops->ctx, FIDO_NVS_KEY_ATT_KEY, scratch->att_key,
                       sizeof(scratch->att_key), &att_key_len);
    if (rc == FIDO_OK && att_key_len != FIDO_ATT_KEY_SIZE) {
        rc = FIDO_ERR_CORRUPT;
    }
    size_t cert_len = 0u;
    if (rc == FIDO_OK) {
        rc = ops->get_blob(ops->ctx, FIDO_NVS_KEY_ATT_CERT, scratch->cert,
                           sizeof(scratch->cert), &cert_len);
    }
    if (rc == FIDO_OK) {
        if (cert_len == 0u || cert_len > FIDO_ATT_CERT_MAX) {
            rc = FIDO_ERR_CORRUPT;
        } else {
            rc = fido_attest_validate(scratch->cert, cert_len,
                                      scratch->master, scratch->att_key, rng);
            if (rc != FIDO_OK) {
                rc = FIDO_ERR_CORRUPT;
            }
        }
    }
    if (rc == FIDO_OK) {
        rc = fido_counter_load(&store->counter, bound);
    }

    if (rc == FIDO_OK) {
        memcpy(store->master_key, scratch->master,
               sizeof(store->master_key));
        memcpy(store->att_key, scratch->att_key, sizeof(store->att_key));
        memcpy(store->att_cert, scratch->cert, cert_len);
        store->att_cert_len = (uint16_t)cert_len;
        store->initialized = true;
        store->storage_ok = true;
    } else {
        store->storage_ok = false;
        store->initialized = false;
        memset(&store->counter, 0, sizeof(store->counter));
    }

out:
    fido_zeroize(scratch, sizeof(*scratch));
    free(scratch);
    return rc;
}

int fido_store_set_enabled(fido_store_t *store, bool enabled)
{
    if (store == NULL || store->ops == NULL) {
        return FIDO_ERR_INVALID_ARG;
    }
    if (!store->storage_ok || !store->initialized) {
        return FIDO_ERR_STATE;
    }
    uint8_t meta[FIDO_META_SIZE];
    encode_meta(meta, store->master_key, true, enabled);
    int rc = store_write_commit(store, FIDO_NVS_KEY_META, meta, sizeof(meta));
    fido_zeroize(meta, sizeof(meta));
    if (rc != FIDO_OK) {
        store->storage_ok = false;
        return rc;
    }
    store->enabled = enabled;
    return FIDO_OK;
}

typedef struct {
    fido_store_t *store;
} counter_commit_ctx_t;

static int commit_counter_bound(void *ctx, uint32_t new_bound)
{
    counter_commit_ctx_t *c = (counter_commit_ctx_t *)ctx;
    fido_store_t *store = c->store;
    if (!fido_counter_valid_bound(new_bound)) {
        return FIDO_ERR_STATE;
    }
    uint8_t ctr[FIDO_CTR_SIZE];
    encode_ctr(ctr, new_bound);
    int rc = store_write_commit(store, FIDO_NVS_KEY_CTR, ctr, sizeof(ctr));
    fido_zeroize(ctr, sizeof(ctr));
    return rc;
}

int fido_store_counter_next(fido_store_t *store, uint32_t *value)
{
    if (store == NULL || value == NULL) {
        return FIDO_ERR_INVALID_ARG;
    }
    if (!store->storage_ok || !store->initialized) {
        return FIDO_ERR_STATE;
    }
    counter_commit_ctx_t c = {.store = store};
    int rc = fido_counter_next(&store->counter, commit_counter_bound, &c,
                               value);
    if (rc == FIDO_ERR_FULL || rc == FIDO_ERR_IO) {
        /* Counter persistence failure must surface as a storage error. */
        store->storage_ok = false;
    }
    return rc;
}

int fido_store_reset(fido_store_t *store)
{
    if (store == NULL || store->ops == NULL || store->ops->erase_all == NULL ||
        store->ops->commit == NULL) {
        return FIDO_ERR_INVALID_ARG;
    }
    const fido_store_ops_t *ops = store->ops;
    fido_rng_t rng = store->rng;
    fido_store_clear(store);
    int rc = ops->erase_all(ops->ctx);
    if (rc == FIDO_OK) {
        rc = ops->commit(ops->ctx);
    }
    store->ops = ops;
    store->rng = rng;
    store->storage_ok = false;
    store->initialized = false;
    return rc;
}

uint32_t fido_store_counter_value(const fido_store_t *store)
{
    if (store == NULL || !store->initialized) {
        return 0u;
    }
    return store->counter.next_value;
}
