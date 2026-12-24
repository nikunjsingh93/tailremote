#pragma once

#include <stddef.h>
#include <stdint.h>

/*
 * The Wayland clipboard through ext-data-control-v1, for desktops that offer it (KDE Plasma and
 * others). It works in the background, while the core protocol needs a focused window.
 * All return TR_DC_UNSUPPORTED on a desktop without it, else as the tr_clipboard_ functions do.
 */
enum { TR_DC_UNSUPPORTED = -2 };

int tr_dc_read(char *mime_out, size_t mime_cap, uint8_t **data_out, size_t *len_out);
int tr_dc_write(const char *mime, const uint8_t *data, size_t len, const char *alt_text, size_t alt_len);
int tr_dc_watch(int stop_fd, void (*changed)(void *userdata, int emptied), void *userdata);
