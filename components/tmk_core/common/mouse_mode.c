/*
 * Mouse-mode decision helpers.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 */

#include "mouse_mode.h"
#include "keymap_const.h"

bool mouse_mode_active(layer_state_t layer_state, layer_state_t default_layer_state)
{
    const layer_state_t mouse_mask = (layer_state_t)1 << MOUSE_LAYER;
    return ((layer_state & mouse_mask) != 0) || ((default_layer_state & mouse_mask) != 0);
}
