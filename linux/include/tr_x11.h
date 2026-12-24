#pragma once

/*
 * X11 backend: screen capture (MIT-SHM + DAMAGE + RandR), input injection (XTEST)
 * and clipboard (ICCCM selections), all over XCB so a lost X server never calls exit().
 * Used only when no Wayland compositor is reachable and DISPLAY is.
 */

#include "tr_capture.h"
#include "tr_outmode.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* True when there is no Wayland compositor but an X server accepts connections. */
bool tr_x11_active(void);

/* RandR monitors. Returns count written (<= max_out), or < 0 on error. */
int tr_x11_list_displays(tr_display_t *out, int max_out);

/* Turn the monitor back on and reset the X screen saver. */
void tr_x11_wake(void);

/* Backend of tr_outmode.h. want_mhz: preferred refresh, 0 = the current one. */
bool tr_x11_outmode_info(const char *id, int32_t want_mhz, tr_outmode_info_t *out);
bool tr_x11_outmode_apply(const char *id, const tr_outmode_t *size, const tr_outmode_t *mode);

typedef struct tr_x11_capture tr_x11_capture_t;

tr_x11_capture_t *tr_x11_capture_create(const char *display_id, int fps, bool show_cursor,
                                        tr_frame_cb on_frame, void *userdata);
void tr_x11_capture_destroy(tr_x11_capture_t *cap);
void tr_x11_capture_set_fps(tr_x11_capture_t *cap, int fps);
void tr_x11_capture_set_show_cursor(tr_x11_capture_t *cap, bool show);
void tr_x11_capture_request_settle(tr_x11_capture_t *cap);

/* Not thread-safe: callers serialise access (tr_input holds its own lock). */
typedef struct tr_x11_input tr_x11_input_t;

tr_x11_input_t *tr_x11_input_create(const char *display_id);
void tr_x11_input_destroy(tr_x11_input_t *in);
void tr_x11_input_set_output(tr_x11_input_t *in, const char *display_id);
void tr_x11_input_move(tr_x11_input_t *in, double norm_x, double norm_y);
void tr_x11_input_move_rel(tr_x11_input_t *in, double dx, double dy);
void tr_x11_input_button(tr_x11_input_t *in, uint32_t dom_button, bool down);
void tr_x11_input_wheel(tr_x11_input_t *in, double dx, double dy);
void tr_x11_input_magnify(tr_x11_input_t *in, bool active, double amount);
void tr_x11_input_key(tr_x11_input_t *in, uint32_t evdev_keycode, bool down, uint8_t mods);
void tr_x11_input_text(tr_x11_input_t *in, const char *utf8);
void tr_x11_input_release_all(tr_x11_input_t *in);

/* Same contracts as tr_clipboard_read / tr_clipboard_write. alt_text is optional plain
 * text offered next to a rich type such as text/html. */
int tr_x11_clipboard_read(char *mime_out, size_t mime_cap, uint8_t **data_out, size_t *len_out);
int tr_x11_clipboard_write(const char *mime, const uint8_t *data, size_t len,
                           const char *alt_text, size_t alt_len);
int tr_x11_clipboard_watch(int stop_fd, void (*changed)(void *userdata, int emptied), void *userdata);
