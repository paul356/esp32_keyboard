/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "fido_common.h"

#include <mbedtls/platform_util.h>

void fido_zeroize(void *buf, size_t len)
{
    if (buf != NULL && len > 0u) {
        mbedtls_platform_zeroize(buf, len);
    }
}
