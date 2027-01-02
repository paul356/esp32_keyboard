/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "fido_counter.h"

#include <string.h>

_Static_assert(FIDO_CTR_WINDOW == 256u, "counter window must be 256");
_Static_assert((FIDO_CTR_MAX_BOUND % FIDO_CTR_WINDOW) == 0u,
               "maximum persisted bound must be 256-aligned");
_Static_assert(FIDO_CTR_MAX_BOUND == 0xFFFFFF00u,
               "maximum persisted bound must be 0xFFFFFF00");

bool fido_counter_valid_bound(uint32_t bound)
{
    return bound >= FIDO_CTR_WINDOW && bound <= FIDO_CTR_MAX_BOUND &&
           (bound % FIDO_CTR_WINDOW) == 0u;
}

void fido_counter_init_first(fido_counter_t *counter, uint32_t initial_bound)
{
    if (counter == NULL) {
        return;
    }
    memset(counter, 0, sizeof(*counter));
    if (!fido_counter_valid_bound(initial_bound)) {
        return;
    }
    counter->valid = true;
    counter->exhausted = false;
    counter->persisted_bound = initial_bound;
    counter->next_value = initial_bound - FIDO_CTR_WINDOW;
}

int fido_counter_load(fido_counter_t *counter, uint32_t persisted_bound)
{
    if (counter == NULL) {
        return FIDO_ERR_INVALID_ARG;
    }
    memset(counter, 0, sizeof(*counter));
    if (!fido_counter_valid_bound(persisted_bound)) {
        return FIDO_ERR_CORRUPT;
    }
    counter->valid = true;
    counter->exhausted = false;
    counter->persisted_bound = persisted_bound;
    /* Skip any unused remainder of the previous window: resume exactly at P. */
    counter->next_value = persisted_bound;
    return FIDO_OK;
}

int fido_counter_next(fido_counter_t *counter, fido_counter_commit_fn commit,
                      void *commit_ctx, uint32_t *value)
{
    if (counter == NULL || value == NULL) {
        return FIDO_ERR_INVALID_ARG;
    }
    if (!counter->valid) {
        return FIDO_ERR_STATE;
    }
    if (counter->exhausted) {
        return FIDO_ERR_EXHAUSTED;
    }

    if (counter->next_value >= counter->persisted_bound) {
        if (counter->persisted_bound >
            (FIDO_CTR_MAX_BOUND - FIDO_CTR_WINDOW)) {
            counter->exhausted = true;
            return FIDO_ERR_EXHAUSTED;
        }
        uint32_t new_bound = counter->persisted_bound + FIDO_CTR_WINDOW;
        if (!fido_counter_valid_bound(new_bound)) {
            counter->exhausted = true;
            return FIDO_ERR_EXHAUSTED;
        }
        if (commit == NULL) {
            return FIDO_ERR_STATE;
        }
        int rc = commit(commit_ctx, new_bound);
        if (rc != FIDO_OK) {
            /* Persisted bound is unchanged; no value may be issued. */
            return rc;
        }
        counter->persisted_bound = new_bound;
    }

    if (counter->next_value >= counter->persisted_bound) {
        return FIDO_ERR_STATE;
    }
    *value = counter->next_value;
    counter->next_value++;
    return FIDO_OK;
}
