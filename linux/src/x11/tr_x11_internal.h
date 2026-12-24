#pragma once

#include "tr_x11.h"

#include <xcb/xcb.h>

enum { TR_X11_MAX_MONITORS = 16 };

/* Connects to $DISPLAY. Returns NULL (never a broken connection) on failure. */
xcb_connection_t *tr_x11_connect(xcb_screen_t **screen_out);

int tr_x11_query_monitors(xcb_connection_t *c, const xcb_screen_t *screen,
                          tr_display_t *out, int max_out);

/* Picks display_id, else the primary monitor, else the first. */
bool tr_x11_pick_monitor(xcb_connection_t *c, const xcb_screen_t *screen,
                         const char *display_id, tr_display_t *out);

xcb_atom_t tr_x11_atom(xcb_connection_t *c, const char *name);

int64_t tr_x11_mono_us(void);
