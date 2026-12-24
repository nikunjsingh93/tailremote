#include "tr_x11_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wayland-client.h>
#include <xcb/dpms.h>
#include <xcb/randr.h>

int64_t tr_x11_mono_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000LL + (int64_t)ts.tv_nsec / 1000LL;
}

xcb_connection_t *tr_x11_connect(xcb_screen_t **screen_out) {
    const char *dpy = getenv("DISPLAY");
    if (!dpy || !dpy[0]) {
        return NULL;
    }
    int screen_no = 0;
    xcb_connection_t *c = xcb_connect(NULL, &screen_no);
    if (!c) {
        return NULL;
    }
    if (xcb_connection_has_error(c)) {
        xcb_disconnect(c);
        return NULL;
    }
    xcb_screen_iterator_t it = xcb_setup_roots_iterator(xcb_get_setup(c));
    for (int i = 0; i < screen_no && it.rem > 1; ++i) {
        xcb_screen_next(&it);
    }
    if (!it.data) {
        xcb_disconnect(c);
        return NULL;
    }
    if (screen_out) {
        *screen_out = it.data;
    }
    return c;
}

bool tr_x11_active(void) {
    const char *dpy = getenv("DISPLAY");
    if (!dpy || !dpy[0]) {
        return false;
    }
    struct wl_display *wl = wl_display_connect(NULL);
    if (wl) {
        wl_display_disconnect(wl);
        return false;
    }
    xcb_connection_t *c = tr_x11_connect(NULL);
    if (!c) {
        return false;
    }
    xcb_disconnect(c);
    return true;
}

xcb_atom_t tr_x11_atom(xcb_connection_t *c, const char *name) {
    xcb_intern_atom_reply_t *r = xcb_intern_atom_reply(
        c, xcb_intern_atom(c, 0, (uint16_t)strlen(name), name), NULL);
    xcb_atom_t a = r ? r->atom : XCB_ATOM_NONE;
    free(r);
    return a;
}

static int mode_refresh_hz(const xcb_randr_mode_info_t *m) {
    uint64_t total = (uint64_t)m->htotal * m->vtotal;
    if (total == 0) {
        return 0;
    }
    uint64_t clock = m->dot_clock;
    if (m->mode_flags & XCB_RANDR_MODE_FLAG_INTERLACE) clock *= 2u;
    if (m->mode_flags & XCB_RANDR_MODE_FLAG_DOUBLE_SCAN) clock /= 2u;
    return (int)((clock + total / 2u) / total);
}

static int output_refresh_hz(xcb_connection_t *c,
                             const xcb_randr_get_screen_resources_current_reply_t *res,
                             xcb_randr_output_t output) {
    if (!res) {
        return 0;
    }
    int hz = 0;
    xcb_randr_get_output_info_reply_t *oi = xcb_randr_get_output_info_reply(
        c, xcb_randr_get_output_info(c, output, res->config_timestamp), NULL);
    if (oi && oi->crtc != XCB_NONE) {
        xcb_randr_get_crtc_info_reply_t *ci = xcb_randr_get_crtc_info_reply(
            c, xcb_randr_get_crtc_info(c, oi->crtc, res->config_timestamp), NULL);
        if (ci) {
            const xcb_randr_mode_info_t *modes =
                xcb_randr_get_screen_resources_current_modes(res);
            int n = xcb_randr_get_screen_resources_current_modes_length(res);
            for (int i = 0; i < n; ++i) {
                if (modes[i].id == ci->mode) {
                    hz = mode_refresh_hz(&modes[i]);
                    break;
                }
            }
        }
        free(ci);
    }
    free(oi);
    return hz;
}

static void atom_name(xcb_connection_t *c, xcb_atom_t atom, char *out, size_t cap) {
    out[0] = '\0';
    xcb_get_atom_name_reply_t *r =
        xcb_get_atom_name_reply(c, xcb_get_atom_name(c, atom), NULL);
    if (r) {
        snprintf(out, cap, "%.*s", xcb_get_atom_name_name_length(r), xcb_get_atom_name_name(r));
        free(r);
    }
}

static bool has_randr_monitors(xcb_connection_t *c) {
    const xcb_query_extension_reply_t *ext = xcb_get_extension_data(c, &xcb_randr_id);
    if (!ext || !ext->present) {
        return false;
    }
    xcb_randr_query_version_reply_t *v =
        xcb_randr_query_version_reply(c, xcb_randr_query_version(c, 1, 5), NULL);
    bool ok = v && (v->major_version > 1 || (v->major_version == 1 && v->minor_version >= 5));
    free(v);
    return ok;
}

int tr_x11_query_monitors(xcb_connection_t *c, const xcb_screen_t *screen,
                          tr_display_t *out, int max_out) {
    int count = 0;
    bool has_primary = false;

    if (has_randr_monitors(c)) {
        xcb_randr_get_screen_resources_current_reply_t *res =
            xcb_randr_get_screen_resources_current_reply(
                c, xcb_randr_get_screen_resources_current(c, screen->root), NULL);
        xcb_randr_get_monitors_reply_t *mons = xcb_randr_get_monitors_reply(
            c, xcb_randr_get_monitors(c, screen->root, 1), NULL);
        if (mons) {
            xcb_randr_monitor_info_iterator_t it = xcb_randr_get_monitors_monitors_iterator(mons);
            for (; it.rem && count < max_out; xcb_randr_monitor_info_next(&it)) {
                const xcb_randr_monitor_info_t *m = it.data;
                if (m->width == 0 || m->height == 0) {
                    continue;
                }
                tr_display_t *d = &out[count++];
                memset(d, 0, sizeof(*d));
                atom_name(c, m->name, d->id, sizeof(d->id));
                if (!d->id[0]) {
                    snprintf(d->id, sizeof(d->id), "x11-%d", count - 1);
                }
                snprintf(d->name, sizeof(d->name), "%s", d->id);
                d->x = m->x;
                d->y = m->y;
                d->width = m->width;
                d->height = m->height;
                d->scale = 1.0f;
                d->primary = m->primary != 0;
                has_primary = has_primary || d->primary;
                if (xcb_randr_monitor_info_outputs_length(m) > 0) {
                    d->refresh_hz =
                        output_refresh_hz(c, res, xcb_randr_monitor_info_outputs(m)[0]);
                }
            }
        }
        free(mons);
        free(res);
    }

    if (count == 0 && max_out > 0) {
        /* No RandR monitor (e.g. nothing plugged in): the root window still has content. */
        xcb_get_geometry_reply_t *g =
            xcb_get_geometry_reply(c, xcb_get_geometry(c, screen->root), NULL);
        if (g && g->width > 0 && g->height > 0) {
            tr_display_t *d = &out[count++];
            memset(d, 0, sizeof(*d));
            snprintf(d->id, sizeof(d->id), "x11-screen");
            snprintf(d->name, sizeof(d->name), "X11 screen");
            d->width = g->width;
            d->height = g->height;
            d->scale = 1.0f;
        }
        free(g);
    }
    if (count > 0 && !has_primary) {
        out[0].primary = true;
    }
    return count;
}

bool tr_x11_pick_monitor(xcb_connection_t *c, const xcb_screen_t *screen,
                         const char *display_id, tr_display_t *out) {
    tr_display_t list[TR_X11_MAX_MONITORS];
    int n = tr_x11_query_monitors(c, screen, list, TR_X11_MAX_MONITORS);
    if (n <= 0) {
        return false;
    }
    int pick = 0;
    for (int i = 0; i < n; ++i) {
        if (list[i].primary) {
            pick = i;
        }
    }
    if (display_id && display_id[0]) {
        for (int i = 0; i < n; ++i) {
            if (strcmp(list[i].id, display_id) == 0) {
                pick = i;
                break;
            }
        }
    }
    *out = list[pick];
    return true;
}

int tr_x11_list_displays(tr_display_t *out, int max_out) {
    xcb_screen_t *screen = NULL;
    xcb_connection_t *c = tr_x11_connect(&screen);
    if (!c) {
        return -1;
    }
    int n = tr_x11_query_monitors(c, screen, out, max_out);
    xcb_disconnect(c);
    return n;
}

void tr_x11_wake(void) {
    xcb_connection_t *c = tr_x11_connect(NULL);
    if (!c) {
        return;
    }
    const xcb_query_extension_reply_t *ext = xcb_get_extension_data(c, &xcb_dpms_id);
    if (ext && ext->present) {
        xcb_dpms_info_reply_t *info = xcb_dpms_info_reply(c, xcb_dpms_info(c), NULL);
        if (info && info->state && info->power_level != XCB_DPMS_DPMS_MODE_ON) {
            xcb_dpms_force_level(c, XCB_DPMS_DPMS_MODE_ON);
        }
        free(info);
    }
    xcb_force_screen_saver(c, XCB_SCREEN_SAVER_RESET);
    /* Round trip so the requests are processed before the connection closes. */
    free(xcb_get_input_focus_reply(c, xcb_get_input_focus(c), NULL));
    xcb_disconnect(c);
}
