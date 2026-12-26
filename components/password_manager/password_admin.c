/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Pure authenticated vault management command execution for BLE admin
 * characteristics 0xE104/0xE105. No logging of frames, names or secrets.
 */

#include "password_admin.h"

#include <string.h>

typedef struct {
    uint8_t opcode;
    uint8_t flags;
    uint8_t mode;
    uint8_t charset_mask;
    uint8_t gen_len;
    const uint8_t *local;
    size_t local_len;
    const char *target;
    size_t target_len;
    bool has_target;
    const char *new_name;
    size_t new_len;
    bool has_new_name;
    const uint8_t *secret;
    size_t secret_len;
    bool sets_password;
} parsed_frame_t;

static uint8_t admin_status_from_pm(pm_status_t st)
{
    switch (st) {
    case PM_OK:
        return PM_ADMIN_STATUS_OK;
    case PM_ERR_INVALID_ARG:
    case PM_ERR_NAME:
    case PM_ERR_PASSWORD:
    case PM_ERR_LOCAL_PASSWORD:
    case PM_ERR_BUFFER_TOO_SMALL:
        return PM_ADMIN_STATUS_INVALID_ARG;
    case PM_ERR_AUTH:
        return PM_ADMIN_STATUS_BAD_AUTH;
    case PM_ERR_LOCKED:
        return PM_ADMIN_STATUS_LOCKED;
    case PM_ERR_NOT_FOUND:
        return PM_ADMIN_STATUS_NOT_FOUND;
    case PM_ERR_FULL:
        return PM_ADMIN_STATUS_FULL;
    case PM_ERR_NOT_INITIALIZED:
        return PM_ADMIN_STATUS_NOT_INITIALIZED;
    case PM_ERR_ALREADY_INITIALIZED:
        return PM_ADMIN_STATUS_ALREADY_INITIALIZED;
    case PM_ERR_BUSY:
        return PM_ADMIN_STATUS_BUSY;
    case PM_ERR_DUPLICATE_NAME:
        return PM_ADMIN_STATUS_DUPLICATE_NAME;
    case PM_ERR_RESERVED_NAME:
        return PM_ADMIN_STATUS_RESERVED_NAME;
    default:
        return PM_ADMIN_STATUS_INTERNAL;
    }
}

static bool parse_frame(const uint8_t *frame, size_t len, parsed_frame_t *out)
{
    if (!frame || !out || len < PM_ADMIN_FRAME_HEADER_LEN ||
        len > PM_ADMIN_FRAME_MAX_LEN) {
        return false;
    }
    if (frame[0] != PM_ADMIN_VERSION) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->opcode = frame[1];
    if (out->opcode < PM_ADMIN_OPCODE_SETUP ||
        out->opcode > PM_ADMIN_OPCODE_DELETE) {
        return false;
    }
    out->flags = frame[2];
    out->mode = frame[3];
    out->charset_mask = frame[4];
    out->gen_len = frame[5];
    size_t local_len = frame[6];
    size_t target_len = frame[7];
    size_t new_len = frame[8];
    size_t secret_len = frame[9];

    size_t total = PM_ADMIN_FRAME_HEADER_LEN + local_len + target_len +
                   new_len + secret_len;
    if (total != len) {
        return false;
    }

    const uint8_t *cursor = frame + PM_ADMIN_FRAME_HEADER_LEN;
    const uint8_t *local = cursor;
    cursor += local_len;
    const uint8_t *target = cursor;
    cursor += target_len;
    const uint8_t *new_name = cursor;
    cursor += new_len;
    const uint8_t *secret = cursor;

    if (out->opcode == PM_ADMIN_OPCODE_UPDATE) {
        if (out->flags == 0u || (out->flags & ~0x03u) != 0u) {
            return false;
        }
    } else if (out->flags != 0u) {
        return false;
    }

    bool sets_password = (out->opcode == PM_ADMIN_OPCODE_ADD) ||
                         (out->opcode == PM_ADMIN_OPCODE_UPDATE &&
                          (out->flags & PM_ADMIN_FLAG_REPLACE_PASSWORD) != 0u);
    out->sets_password = sets_password;
    if (sets_password) {
        if (out->mode != PM_ADMIN_MODE_GENERATE &&
            out->mode != PM_ADMIN_MODE_MANUAL) {
            return false;
        }
    } else if (out->mode != 0u) {
        return false;
    }

    bool generate = sets_password && out->mode == PM_ADMIN_MODE_GENERATE;
    if (generate) {
        if (out->charset_mask == 0u ||
            (out->charset_mask & ~(uint8_t)PM_CHARSET_ALL) != 0u) {
            return false;
        }
        if (out->gen_len < PM_GEN_MIN_LEN || out->gen_len > PM_GEN_MAX_LEN) {
            return false;
        }
    } else if (out->charset_mask != 0u || out->gen_len != 0u) {
        return false;
    }

    out->local = local;
    out->local_len = local_len;
    if (pm_validate_local_password((const char *)local, local_len) != PM_OK) {
        return false;
    }

    bool needs_target = (out->opcode == PM_ADMIN_OPCODE_UPDATE) ||
                        (out->opcode == PM_ADMIN_OPCODE_DELETE);
    if (needs_target) {
        if (target_len == 0u) {
            return false;
        }
        const char *trimmed = NULL;
        size_t trimmed_len = 0;
        pm_trim_name((const char *)target, target_len, &trimmed, &trimmed_len);
        if (trimmed_len < PM_NAME_MIN_LEN || trimmed_len > PM_NAME_MAX_LEN) {
            return false;
        }
        if (pm_validate_name(trimmed, trimmed_len) != PM_OK) {
            return false;
        }
        out->target = trimmed;
        out->target_len = trimmed_len;
        out->has_target = true;
    } else if (target_len != 0u) {
        return false;
    }

    bool needs_new_name = (out->opcode == PM_ADMIN_OPCODE_ADD) ||
                          (out->opcode == PM_ADMIN_OPCODE_UPDATE &&
                           (out->flags & PM_ADMIN_FLAG_CHANGE_NAME) != 0u);
    if (needs_new_name) {
        if (new_len == 0u) {
            return false;
        }
        const char *trimmed = NULL;
        size_t trimmed_len = 0;
        pm_trim_name((const char *)new_name, new_len, &trimmed, &trimmed_len);
        if (trimmed_len < PM_NAME_MIN_LEN || trimmed_len > PM_NAME_MAX_LEN) {
            return false;
        }
        if (pm_validate_name(trimmed, trimmed_len) != PM_OK) {
            return false;
        }
        out->new_name = trimmed;
        out->new_len = trimmed_len;
        out->has_new_name = true;
    } else if (new_len != 0u) {
        return false;
    }

    bool manual = sets_password && out->mode == PM_ADMIN_MODE_MANUAL;
    if (manual) {
        if (secret_len < PM_PASSWORD_MIN_LEN || secret_len > PM_PASSWORD_MAX_LEN) {
            return false;
        }
        if (pm_validate_password((const char *)secret, secret_len) != PM_OK) {
            return false;
        }
    } else if (secret_len != 0u) {
        return false;
    }
    out->secret = secret;
    out->secret_len = secret_len;
    return true;
}

static void admin_rng(void *ctx, uint8_t *buf, size_t len)
{
    pm_vault_t *vault = (pm_vault_t *)ctx;
    vault->ops.random_bytes(vault->ops.ctx, buf, len);
}

static pm_status_t admin_prepare_password(pm_vault_t *vault,
                                          const parsed_frame_t *p,
                                          uint8_t generated[PM_PASSWORD_MAX_LEN + 1u],
                                          const char **out_password,
                                          size_t *out_len)
{
    *out_password = NULL;
    *out_len = 0;
    if (!p->sets_password) {
        return PM_OK;
    }
    if (p->mode == PM_ADMIN_MODE_MANUAL) {
        *out_password = (const char *)p->secret;
        *out_len = p->secret_len;
        return PM_OK;
    }
    pm_status_t st = pm_generate_password((char *)generated,
                                          PM_PASSWORD_MAX_LEN + 1u,
                                          p->gen_len, p->charset_mask,
                                          admin_rng, vault);
    if (st != PM_OK) {
        return st;
    }
    *out_password = (const char *)generated;
    *out_len = p->gen_len;
    return PM_OK;
}

void pm_admin_execute(pm_vault_t *vault,
                      const uint8_t *frame, size_t frame_len,
                      bool busy,
                      uint8_t result[PM_ADMIN_RESULT_LEN])
{
    if (!result) {
        return;
    }
    uint8_t opcode_echo = (frame && frame_len >= 2u) ? frame[1] : 0u;
    uint8_t status = PM_ADMIN_STATUS_INTERNAL;
    uint8_t frame_copy[PM_ADMIN_FRAME_MAX_LEN];
    uint8_t vault_key[PM_KEY_LEN];
    uint8_t generated[PM_PASSWORD_MAX_LEN + 1u];
    parsed_frame_t parsed;
    pm_vault_ref_t ref;
    memset(frame_copy, 0, sizeof(frame_copy));
    memset(vault_key, 0, sizeof(vault_key));
    memset(generated, 0, sizeof(generated));
    memset(&parsed, 0, sizeof(parsed));
    memset(&ref, 0, sizeof(ref));

    bool copied = false;
    if (frame && frame_len > 0u && frame_len <= PM_ADMIN_FRAME_MAX_LEN) {
        memcpy(frame_copy, frame, frame_len);
        copied = true;
    }

    if (!vault) {
        status = PM_ADMIN_STATUS_INTERNAL;
        goto finish;
    }

    if (!copied || !parse_frame(frame_copy, frame_len, &parsed)) {
        status = PM_ADMIN_STATUS_INVALID_ARG;
        goto finish;
    }

    if ((parsed.has_target &&
         pm_name_is_reserved(parsed.target, parsed.target_len)) ||
        (parsed.has_new_name &&
         pm_name_is_reserved(parsed.new_name, parsed.new_len))) {
        status = PM_ADMIN_STATUS_RESERVED_NAME;
        goto finish;
    }

    bool initialized = false;
    pm_status_t st = pm_vault_probe(vault, &initialized);
    if (st != PM_OK) {
        status = PM_ADMIN_STATUS_INTERNAL;
        goto finish;
    }
    if (parsed.opcode == PM_ADMIN_OPCODE_SETUP) {
        if (initialized) {
            status = PM_ADMIN_STATUS_ALREADY_INITIALIZED;
            goto finish;
        }
    } else if (!initialized) {
        status = PM_ADMIN_STATUS_NOT_INITIALIZED;
        goto finish;
    }

    if (busy) {
        status = PM_ADMIN_STATUS_BUSY;
        goto finish;
    }

    if (pm_vault_lockout_remaining_s(vault) > 0u) {
        status = PM_ADMIN_STATUS_LOCKED;
        goto finish;
    }

    if (parsed.opcode == PM_ADMIN_OPCODE_SETUP) {
        st = pm_vault_setup(vault, (const char *)parsed.local, parsed.local_len);
        pm_vault_lock(vault);
        status = admin_status_from_pm(st);
        goto finish;
    }

    st = pm_vault_admin_authenticate(vault, (const char *)parsed.local,
                                     parsed.local_len, vault_key);
    if (st != PM_OK) {
        status = admin_status_from_pm(st);
        goto finish;
    }

    const char *password = NULL;
    size_t password_len = 0;
    if (parsed.opcode == PM_ADMIN_OPCODE_ADD) {
        st = admin_prepare_password(vault, &parsed, generated,
                                    &password, &password_len);
        if (st == PM_OK) {
            st = pm_vault_manage_add(vault, vault_key,
                                     parsed.new_name, parsed.new_len,
                                     password, password_len);
        }
    } else if (parsed.opcode == PM_ADMIN_OPCODE_UPDATE) {
        st = pm_vault_manage_lookup(vault, parsed.target, parsed.target_len, &ref);
        if (st == PM_OK) {
            st = admin_prepare_password(vault, &parsed, generated,
                                        &password, &password_len);
        }
        if (st == PM_OK) {
            const char *new_name = (parsed.flags & PM_ADMIN_FLAG_CHANGE_NAME)
                                       ? parsed.new_name : NULL;
            size_t new_name_len = (parsed.flags & PM_ADMIN_FLAG_CHANGE_NAME)
                                      ? parsed.new_len : 0u;
            const char *new_password =
                (parsed.flags & PM_ADMIN_FLAG_REPLACE_PASSWORD) ? password : NULL;
            size_t new_password_len =
                (parsed.flags & PM_ADMIN_FLAG_REPLACE_PASSWORD) ? password_len : 0u;
            st = pm_vault_manage_update(vault, vault_key, &ref,
                                        new_name, new_name_len,
                                        new_password, new_password_len);
        }
    } else if (parsed.opcode == PM_ADMIN_OPCODE_DELETE) {
        st = pm_vault_manage_lookup(vault, parsed.target, parsed.target_len, &ref);
        if (st == PM_OK) {
            st = pm_vault_manage_delete(vault, &ref);
        }
    } else {
        st = PM_ERR_INVALID_ARG;
    }
    status = admin_status_from_pm(st);

finish:
    {
        uint32_t remaining = vault ? pm_vault_lockout_remaining_s(vault) : 0u;
        if (remaining > PM_LOCKOUT_MAX_S) {
            remaining = PM_LOCKOUT_MAX_S;
        }
        memset(result, 0, PM_ADMIN_RESULT_LEN);
        result[0] = PM_ADMIN_VERSION;
        result[1] = opcode_echo;
        result[2] = status;
        result[3] = 0u;
        result[4] = (uint8_t)(remaining & 0xFFu);
        result[5] = (uint8_t)((remaining >> 8) & 0xFFu);
        result[6] = 0u;
        result[7] = 0u;
    }
    pm_secure_zero(vault_key, sizeof(vault_key));
    pm_secure_zero(generated, sizeof(generated));
    pm_secure_zero(frame_copy, sizeof(frame_copy));
    pm_secure_zero(&parsed, sizeof(parsed));
    pm_secure_zero(&ref, sizeof(ref));
}
