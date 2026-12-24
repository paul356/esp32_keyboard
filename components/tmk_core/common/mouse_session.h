/*
 * Serialization for mouse-key state, report delivery and route transitions.
 *
 * On ESP targets this is a recursive mutex. Host tests link the no-op build.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 */

#ifndef MOUSE_SESSION_H
#define MOUSE_SESSION_H

#ifdef __cplusplus
extern "C" {
#endif

void mouse_session_lock_init(void);
void mouse_session_lock(void);
void mouse_session_unlock(void);

#ifdef __cplusplus
}
#endif

#endif /* MOUSE_SESSION_H */
