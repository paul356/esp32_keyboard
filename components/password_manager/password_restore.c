/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pure encrypted vault restore protocol engine for BLE 0xE104/0xE105
 * opcodes 5..9. Raw metadata and v3 record blobs are staged byte-for-byte in
 * the inactive vault namespace; commit atomically switches the control-state
 * active slot and revision. No decryption or plaintext handling happens here.
 */

#include "password_restore.h"

#include <string.h>

static bool restore_ops_valid(const pm_restore_ops_t *ops)
{
    return ops &&
           ops->clear_namespace &&
           ops->kv_read &&
           ops->kv_write &&
           ops->kv_iterate &&
           ops->control_read &&
           ops->control_write &&
           ops->control_clear;
}

static uint8_t restore_other_slot(uint8_t slot)
{
    return (slot == PM_VAULT_SLOT_A) ? PM_VAULT_SLOT_B : PM_VAULT_SLOT_A;
}

static uint64_t restore_get_u64le(const uint8_t *p)
{
    uint64_t value = 0;
    for (size_t i = 0; i < 8u; i++) {
        value |= ((uint64_t)p[i]) << (i * 8u);
    }
    return value;
}

static void restore_set_result(uint8_t result[PM_RESTORE_RESULT_LEN],
                               uint8_t opcode, uint8_t status, uint16_t value)
{
    if (!result) {
        return;
    }
    memset(result, 0, PM_RESTORE_RESULT_LEN);
    result[0] = (uint8_t)PM_RESTORE_VERSION;
    result[1] = opcode;
    result[2] = status;
    result[3] = 0u;
    if (status == PM_RESTORE_STATUS_OK) {
        result[4] = (uint8_t)(value & 0xFFu);
        result[5] = (uint8_t)((value >> 8) & 0xFFu);
    }
    result[6] = 0u;
    result[7] = 0u;
}

static void restore_clear_session(pm_restore_t *restore)
{
    if (!restore) {
        return;
    }
    restore->active = false;
    restore->meta_received = false;
    restore->expected_count = 0u;
    restore->next_index = 0u;
    restore->staging_slot = 0u;
    restore->begin_active_slot = 0u;
    restore->requested_revision = 0u;
    pm_secure_zero(restore->staged_names, sizeof(restore->staged_names));
}

static int restore_read_control(pm_restore_t *restore, pm_vault_control_t *ctrl)
{
    if (!restore || !ctrl) {
        return -1;
    }
    memset(ctrl, 0, sizeof(*ctrl));
    if (restore->ops.control_read(restore->ops.ctx, ctrl) != 0) {
        memset(ctrl, 0, sizeof(*ctrl));
        return -1;
    }
    if (!ctrl->present) {
        ctrl->active_slot = PM_VAULT_SLOT_A;
        ctrl->revision = 0u;
    }
    if (ctrl->active_slot > PM_VAULT_SLOT_B) {
        memset(ctrl, 0, sizeof(*ctrl));
        return -1;
    }
    return 0;
}

static bool restore_clear_inactive_with_ctrl(pm_restore_t *restore,
                                             const pm_vault_control_t *ctrl)
{
    uint8_t inactive = restore_other_slot(ctrl->active_slot);
    restore_clear_session(restore);
    return restore->ops.clear_namespace(restore->ops.ctx, inactive) == 0;
}

/* Drop the RAM session and clear the inactive/staging namespace. Uses the
 * current control state when readable, otherwise the recorded staging slot. */
static bool restore_discard_stage(pm_restore_t *restore)
{
    if (!restore) {
        return false;
    }
    bool have_slot = false;
    uint8_t slot = restore->staging_slot;
    pm_vault_control_t ctrl;
    if (restore_read_control(restore, &ctrl) == 0) {
        slot = restore_other_slot(ctrl.active_slot);
        have_slot = true;
    } else if (restore->active) {
        have_slot = true;
    }
    restore_clear_session(restore);
    if (!have_slot) {
        return false;
    }
    return restore->ops.clear_namespace(restore->ops.ctx, slot) == 0;
}

pm_status_t pm_restore_init(pm_restore_t *restore, const pm_restore_ops_t *ops)
{
    if (!restore || !restore_ops_valid(ops)) {
        return PM_ERR_INVALID_ARG;
    }
    memset(restore, 0, sizeof(*restore));
    restore->ops = *ops;
    return PM_OK;
}

void pm_restore_reset(pm_restore_t *restore)
{
    if (!restore || !restore_ops_valid(&restore->ops)) {
        return;
    }
    (void)restore_discard_stage(restore);
}

pm_status_t pm_restore_factory_reset(pm_restore_t *restore)
{
    if (!restore || !restore_ops_valid(&restore->ops)) {
        return PM_ERR_INVALID_ARG;
    }
    restore_clear_session(restore);
    bool failed = false;
    if (restore->ops.clear_namespace(restore->ops.ctx, PM_VAULT_SLOT_A) != 0) {
        failed = true;
    }
    if (restore->ops.clear_namespace(restore->ops.ctx, PM_VAULT_SLOT_B) != 0) {
        failed = true;
    }
    if (restore->ops.control_clear(restore->ops.ctx) != 0) {
        failed = true;
    }
    return failed ? PM_ERR_STORAGE : PM_OK;
}

static bool restore_staged_name_exists(const pm_restore_t *restore,
                                       const char *name, size_t name_len)
{
    for (size_t i = 0; i < restore->next_index; i++) {
        size_t len = 0;
        while (len < PM_NAME_MAX_LEN && restore->staged_names[i][len] != '\0') {
            len++;
        }
        if (pm_name_canonical_equal(restore->staged_names[i], len,
                                    name, name_len)) {
            return true;
        }
    }
    return false;
}

typedef struct {
    pm_restore_t *restore;
    bool seen[PM_RESTORE_MAX_RECORDS];
    size_t count;
    bool bad_structure;
    bool storage_error;
    bool saw_meta;
} restore_validate_ctx_t;

static int restore_validate_key_cb(void *arg, const char *key)
{
    restore_validate_ctx_t *ctx = (restore_validate_ctx_t *)arg;
    pm_restore_t *restore = ctx->restore;
    if (!key) {
        ctx->bad_structure = true;
        return 1;
    }
    if (strcmp(key, PM_META_NVS_KEY) == 0) {
        if (ctx->saw_meta) {
            ctx->bad_structure = true;
            return 1;
        }
        ctx->saw_meta = true;
        return 0;
    }
    size_t key_len = 0;
    while (key_len < PM_NVS_KEY_SIZE && key[key_len] != '\0') {
        key_len++;
    }
    if (key_len < PM_NAME_MIN_LEN || key_len > PM_NAME_MAX_LEN ||
        pm_validate_name(key, key_len) != PM_OK ||
        key[0] == ' ' || key[key_len - 1u] == ' ' ||
        pm_name_is_reserved(key, key_len)) {
        ctx->bad_structure = true;
        return 1;
    }
    size_t idx = PM_RESTORE_MAX_RECORDS;
    for (size_t i = 0; i < restore->expected_count; i++) {
        if (strcmp(restore->staged_names[i], key) == 0) {
            idx = i;
            break;
        }
    }
    if (idx == PM_RESTORE_MAX_RECORDS || ctx->seen[idx]) {
        ctx->bad_structure = true;
        return 1;
    }

    uint8_t blob[PM_RECORD_BLOB_MAX];
    memset(blob, 0, sizeof(blob));
    size_t len = 0;
    int r = restore->ops.kv_read(restore->ops.ctx, restore->staging_slot,
                                 key, blob, sizeof(blob), &len);
    if (r < 0) {
        ctx->storage_error = true;
        pm_secure_zero(blob, sizeof(blob));
        return 1;
    }
    if (r == 1 || len < PM_RECORD_BLOB_MIN || len > PM_RECORD_BLOB_MAX) {
        ctx->bad_structure = true;
        pm_secure_zero(blob, sizeof(blob));
        return 1;
    }
    pm_record_info_t info;
    memset(&info, 0, sizeof(info));
    bool ok = pm_record_parse_blob(blob, len, &info) == PM_OK &&
              info.name_len == key_len &&
              memcmp(info.name, key, key_len) == 0 &&
              !pm_name_is_reserved(info.name, info.name_len);
    if (!ok) {
        ctx->bad_structure = true;
    } else {
        for (size_t i = 0; i < restore->expected_count; i++) {
            if (!ctx->seen[i]) {
                continue;
            }
            size_t prev_len = 0;
            while (prev_len < PM_NAME_MAX_LEN &&
                   restore->staged_names[i][prev_len] != '\0') {
                prev_len++;
            }
            if (pm_name_canonical_equal(restore->staged_names[i], prev_len,
                                        info.name, info.name_len)) {
                ctx->bad_structure = true;
                break;
            }
        }
    }
    pm_secure_zero(&info, sizeof(info));
    pm_secure_zero(blob, sizeof(blob));
    if (ctx->bad_structure) {
        return 1;
    }
    ctx->seen[idx] = true;
    ctx->count++;
    return 0;
}

static uint8_t restore_validate_stage(pm_restore_t *restore)
{
    uint8_t meta[PM_META_BLOB_LEN];
    memset(meta, 0, sizeof(meta));
    size_t meta_len = 0;
    int mr = restore->ops.kv_read(restore->ops.ctx, restore->staging_slot,
                                  PM_META_NVS_KEY, meta, sizeof(meta), &meta_len);
    if (mr < 0) {
        pm_secure_zero(meta, sizeof(meta));
        return PM_RESTORE_STATUS_INTERNAL;
    }
    if (mr == 1 || meta_len != PM_META_BLOB_LEN) {
        pm_secure_zero(meta, sizeof(meta));
        return PM_RESTORE_STATUS_INVALID_ARG;
    }
    pm_meta_fields_t fields;
    memset(&fields, 0, sizeof(fields));
    pm_status_t mst = pm_meta_parse_blob(meta, meta_len, &fields);
    pm_secure_zero(&fields, sizeof(fields));
    pm_secure_zero(meta, sizeof(meta));
    if (mst != PM_OK) {
        return PM_RESTORE_STATUS_INVALID_ARG;
    }

    restore_validate_ctx_t v;
    memset(&v, 0, sizeof(v));
    v.restore = restore;
    int ir = restore->ops.kv_iterate(restore->ops.ctx, restore->staging_slot,
                                     restore_validate_key_cb, &v);
    if (v.bad_structure) {
        return PM_RESTORE_STATUS_INVALID_ARG;
    }
    if (ir < 0 || v.storage_error) {
        return PM_RESTORE_STATUS_INTERNAL;
    }
    if (!v.saw_meta || v.count != restore->expected_count) {
        return PM_RESTORE_STATUS_INVALID_ARG;
    }
    for (size_t i = 0; i < restore->expected_count; i++) {
        if (!v.seen[i]) {
            return PM_RESTORE_STATUS_INVALID_ARG;
        }
    }
    return PM_RESTORE_STATUS_OK;
}

static uint8_t restore_handle_begin(pm_restore_t *restore,
                                    const uint8_t *frame, size_t frame_len,
                                    uint16_t *value_out)
{
    *value_out = 0u;
    if (frame_len == PM_RESTORE_BEGIN_SHORT_FRAME_LEN) {
        (void)restore_discard_stage(restore);
        return PM_RESTORE_STATUS_REVISION_REQUIRED;
    }
    if (frame_len != PM_RESTORE_BEGIN_FRAME_LEN) {
        (void)restore_discard_stage(restore);
        return PM_RESTORE_STATUS_INVALID_ARG;
    }
    uint16_t count = (uint16_t)frame[2] | ((uint16_t)frame[3] << 8);
    if (count > PM_RESTORE_MAX_RECORDS) {
        (void)restore_discard_stage(restore);
        return PM_RESTORE_STATUS_INVALID_ARG;
    }
    uint64_t requested = restore_get_u64le(&frame[4]);
    if (requested == UINT64_MAX) {
        (void)restore_discard_stage(restore);
        return PM_RESTORE_STATUS_INTERNAL;
    }
    pm_vault_control_t ctrl;
    if (restore_read_control(restore, &ctrl) != 0) {
        (void)restore_discard_stage(restore);
        return PM_RESTORE_STATUS_INTERNAL;
    }
    if (requested <= ctrl.revision) {
        (void)restore_discard_stage(restore);
        return PM_RESTORE_STATUS_REVISION_STALE;
    }
    if (!restore_clear_inactive_with_ctrl(restore, &ctrl)) {
        return PM_RESTORE_STATUS_INTERNAL;
    }
    restore->active = true;
    restore->meta_received = false;
    restore->expected_count = (uint8_t)count;
    restore->next_index = 0u;
    restore->begin_active_slot = ctrl.active_slot;
    restore->staging_slot = restore_other_slot(ctrl.active_slot);
    restore->requested_revision = requested;
    return PM_RESTORE_STATUS_OK;
}

static uint8_t restore_handle_meta(pm_restore_t *restore,
                                   const uint8_t *frame, size_t frame_len,
                                   uint16_t *value_out)
{
    *value_out = 0u;
    if (frame_len != PM_RESTORE_META_FRAME_LEN) {
        (void)restore_discard_stage(restore);
        return PM_RESTORE_STATUS_INVALID_ARG;
    }
    if (!restore->active) {
        return PM_RESTORE_STATUS_NOT_ACTIVE;
    }
    if (restore->meta_received) {
        return PM_RESTORE_STATUS_SEQUENCE;
    }
    pm_meta_fields_t fields;
    memset(&fields, 0, sizeof(fields));
    pm_status_t mst = pm_meta_parse_blob(&frame[2], PM_META_BLOB_LEN, &fields);
    pm_secure_zero(&fields, sizeof(fields));
    if (mst != PM_OK) {
        (void)restore_discard_stage(restore);
        return PM_RESTORE_STATUS_INVALID_ARG;
    }
    int rc = restore->ops.kv_write(restore->ops.ctx, restore->staging_slot,
                                   PM_META_NVS_KEY, &frame[2], PM_META_BLOB_LEN);
    if (rc != 0) {
        (void)restore_discard_stage(restore);
        return (rc == PM_KV_ERR_FULL) ? PM_RESTORE_STATUS_FULL
                                      : PM_RESTORE_STATUS_INTERNAL;
    }
    restore->meta_received = true;
    *value_out = (uint16_t)restore->next_index;
    return PM_RESTORE_STATUS_OK;
}

static uint8_t restore_handle_record(pm_restore_t *restore,
                                     const uint8_t *frame, size_t frame_len,
                                     uint16_t *value_out)
{
    *value_out = 0u;
    if (frame_len < PM_RESTORE_RECORD_HEADER_LEN ||
        frame_len > PM_RESTORE_RECORD_FRAME_MAX_LEN) {
        (void)restore_discard_stage(restore);
        return PM_RESTORE_STATUS_INVALID_ARG;
    }
    uint8_t blob_len = frame[4];
    if (blob_len < PM_RECORD_BLOB_MIN || blob_len > PM_RECORD_BLOB_MAX ||
        frame_len != PM_RESTORE_RECORD_HEADER_LEN + (size_t)blob_len) {
        (void)restore_discard_stage(restore);
        return PM_RESTORE_STATUS_INVALID_ARG;
    }
    if (!restore->active) {
        return PM_RESTORE_STATUS_NOT_ACTIVE;
    }
    if (!restore->meta_received) {
        return PM_RESTORE_STATUS_SEQUENCE;
    }
    pm_record_info_t info;
    memset(&info, 0, sizeof(info));
    if (pm_record_parse_blob(&frame[5], blob_len, &info) != PM_OK ||
        pm_name_is_reserved(info.name, info.name_len)) {
        pm_secure_zero(&info, sizeof(info));
        (void)restore_discard_stage(restore);
        return PM_RESTORE_STATUS_INVALID_ARG;
    }
    if (restore_staged_name_exists(restore, info.name, info.name_len)) {
        pm_secure_zero(&info, sizeof(info));
        (void)restore_discard_stage(restore);
        return PM_RESTORE_STATUS_INVALID_ARG;
    }
    uint16_t slot = (uint16_t)frame[2] | ((uint16_t)frame[3] << 8);
    if (slot != restore->next_index || slot >= restore->expected_count) {
        pm_secure_zero(&info, sizeof(info));
        return PM_RESTORE_STATUS_SEQUENCE;
    }
    int rc = restore->ops.kv_write(restore->ops.ctx, restore->staging_slot,
                                   info.name, &frame[5], blob_len);
    if (rc != 0) {
        pm_secure_zero(&info, sizeof(info));
        (void)restore_discard_stage(restore);
        return (rc == PM_KV_ERR_FULL) ? PM_RESTORE_STATUS_FULL
                                      : PM_RESTORE_STATUS_INTERNAL;
    }
    memcpy(restore->staged_names[restore->next_index], info.name,
           info.name_len);
    restore->staged_names[restore->next_index][info.name_len] = '\0';
    restore->next_index++;
    pm_secure_zero(&info, sizeof(info));
    *value_out = (uint16_t)restore->next_index;
    return PM_RESTORE_STATUS_OK;
}

static uint8_t restore_handle_commit(pm_restore_t *restore, pm_vault_t *vault,
                                     const uint8_t *frame, size_t frame_len,
                                     uint16_t *value_out)
{
    *value_out = 0u;
    if (frame_len == PM_RESTORE_COMMIT_SHORT_FRAME_LEN) {
        (void)restore_discard_stage(restore);
        return PM_RESTORE_STATUS_REVISION_REQUIRED;
    }
    if (frame_len != PM_RESTORE_COMMIT_FRAME_LEN) {
        (void)restore_discard_stage(restore);
        return PM_RESTORE_STATUS_INVALID_ARG;
    }
    if (!restore->active) {
        (void)restore_discard_stage(restore);
        return PM_RESTORE_STATUS_NOT_ACTIVE;
    }
    if (!restore->meta_received ||
        restore->next_index != restore->expected_count) {
        (void)restore_discard_stage(restore);
        return PM_RESTORE_STATUS_INCOMPLETE;
    }
    uint64_t requested = restore_get_u64le(&frame[2]);
    if (requested == UINT64_MAX) {
        (void)restore_discard_stage(restore);
        return PM_RESTORE_STATUS_INTERNAL;
    }
    if (requested != restore->requested_revision) {
        (void)restore_discard_stage(restore);
        return PM_RESTORE_STATUS_INVALID_ARG;
    }

    pm_vault_control_t ctrl;
    if (restore_read_control(restore, &ctrl) != 0) {
        (void)restore_discard_stage(restore);
        return PM_RESTORE_STATUS_INTERNAL;
    }
    if (requested <= ctrl.revision) {
        (void)restore_discard_stage(restore);
        return PM_RESTORE_STATUS_REVISION_STALE;
    }
    if (restore->staging_slot != restore_other_slot(ctrl.active_slot) ||
        restore->begin_active_slot != ctrl.active_slot) {
        (void)restore_discard_stage(restore);
        return PM_RESTORE_STATUS_INTERNAL;
    }

    uint8_t vst = restore_validate_stage(restore);
    if (vst != PM_RESTORE_STATUS_OK) {
        (void)restore_discard_stage(restore);
        return vst;
    }

    int wrc = restore->ops.control_write(restore->ops.ctx,
                                         restore->staging_slot, requested);
    if (wrc != 0) {
        (void)restore_discard_stage(restore);
        return (wrc == PM_KV_ERR_FULL) ? PM_RESTORE_STATUS_FULL
                                       : PM_RESTORE_STATUS_INTERNAL;
    }

    uint16_t count = (uint16_t)restore->expected_count;
    uint8_t new_active = restore->staging_slot;
    uint8_t old_active = restore_other_slot(new_active);
    if (vault) {
        pm_vault_lock(vault);
        pm_lockout_init(&vault->lockout);
    }
    restore_clear_session(restore);
    /* The old active namespace is now inactive. Cleanup failure is not a
     * commit failure: the new active vault is authoritative and the next
     * init/begin/factory reset retries erasing the inactive namespace. */
    (void)restore->ops.clear_namespace(restore->ops.ctx, old_active);
    *value_out = count;
    return PM_RESTORE_STATUS_OK;
}

void pm_restore_execute(pm_restore_t *restore, pm_vault_t *vault,
                        const uint8_t *frame, size_t frame_len,
                        bool busy,
                        uint8_t result[PM_RESTORE_RESULT_LEN])
{
    if (!result) {
        return;
    }
    uint8_t opcode_echo = (frame && frame_len >= 2u) ? frame[1] : 0u;
    if (!restore || !restore_ops_valid(&restore->ops) || !vault) {
        restore_set_result(result, opcode_echo, PM_RESTORE_STATUS_INTERNAL, 0u);
        return;
    }
    if (!frame || frame_len < 2u) {
        (void)restore_discard_stage(restore);
        restore_set_result(result, opcode_echo, PM_RESTORE_STATUS_INVALID_ARG, 0u);
        return;
    }
    uint8_t opcode = frame[1];
    if (frame[0] != PM_RESTORE_VERSION) {
        if (opcode >= PM_RESTORE_OPCODE_BEGIN && opcode <= PM_RESTORE_OPCODE_ABORT) {
            (void)restore_discard_stage(restore);
        }
        restore_set_result(result, opcode, PM_RESTORE_STATUS_INVALID_ARG, 0u);
        return;
    }
    if (opcode < PM_RESTORE_OPCODE_BEGIN || opcode > PM_RESTORE_OPCODE_ABORT) {
        restore_set_result(result, opcode, PM_RESTORE_STATUS_INVALID_ARG, 0u);
        return;
    }
    if (busy && opcode != PM_RESTORE_OPCODE_ABORT) {
        restore_set_result(result, opcode, PM_RESTORE_STATUS_BUSY, 0u);
        return;
    }

    uint8_t status = PM_RESTORE_STATUS_INTERNAL;
    uint16_t value = 0u;
    switch (opcode) {
    case PM_RESTORE_OPCODE_BEGIN:
        status = restore_handle_begin(restore, frame, frame_len, &value);
        break;
    case PM_RESTORE_OPCODE_META:
        status = restore_handle_meta(restore, frame, frame_len, &value);
        break;
    case PM_RESTORE_OPCODE_RECORD:
        status = restore_handle_record(restore, frame, frame_len, &value);
        break;
    case PM_RESTORE_OPCODE_COMMIT:
        status = restore_handle_commit(restore, vault, frame, frame_len, &value);
        break;
    case PM_RESTORE_OPCODE_ABORT:
        if (frame_len != PM_RESTORE_ABORT_FRAME_LEN) {
            (void)restore_discard_stage(restore);
            status = PM_RESTORE_STATUS_INVALID_ARG;
        } else {
            (void)restore_discard_stage(restore);
            status = PM_RESTORE_STATUS_OK;
        }
        value = 0u;
        break;
    default:
        status = PM_RESTORE_STATUS_INVALID_ARG;
        break;
    }
    restore_set_result(result, opcode, status,
                       (status == PM_RESTORE_STATUS_OK) ? value : 0u);
}
