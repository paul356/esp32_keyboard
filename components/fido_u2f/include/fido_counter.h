/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Global monotonic U2F signature counter with persisted exclusive upper
 * bounds (design section 4.3).
 *
 * The NVS counter stores the persisted exclusive upper bound P, always a
 * multiple of 256 in [256, 0xFFFFFF00]. Before any value v is issued, the
 * invariant v < P must hold with P already persisted. On first initialization
 * the initial bound is 256 and the first boot may issue values [0, 256). On
 * later boots the state resumes at P (skipping any unused remainder) and must
 * persist P' = P + 256 before issuing P. When the next reservation would
 * overflow (P = 0xFFFFFF00), the counter is exhausted and fails closed.
 */

#pragma once

#include "fido_common.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool valid;
    bool exhausted;
    uint32_t persisted_bound; /* exclusive upper bound P */
    uint32_t next_value;      /* next value to issue */
} fido_counter_t;

/* Persist a new bound through the storage layer. Returns FIDO_OK on commit
 * success. Must not mutate storage on failure. */
typedef int (*fido_counter_commit_fn)(void *ctx, uint32_t new_bound);

void fido_counter_init_first(fido_counter_t *counter, uint32_t initial_bound);
int fido_counter_load(fido_counter_t *counter, uint32_t persisted_bound);
int fido_counter_next(fido_counter_t *counter, fido_counter_commit_fn commit,
                      void *commit_ctx, uint32_t *value);
bool fido_counter_valid_bound(uint32_t bound);

#ifdef __cplusplus
}
#endif
