/*
 * Mouse-mode decision helpers.
 *
 * Pure logic shared by action handling and host tests.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 */

#ifndef MOUSE_MODE_H
#define MOUSE_MODE_H

#include <stdbool.h>
#include "action_layer.h"

#ifdef __cplusplus
extern "C" {
#endif

bool mouse_mode_active(layer_state_t layer_state, layer_state_t default_layer_state);

#ifdef __cplusplus
}
#endif

#endif /* MOUSE_MODE_H */
