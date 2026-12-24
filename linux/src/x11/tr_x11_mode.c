/* Monitor resolution over RandR. Sizes the monitor lacks are done with a CRTC transform. */
#include "tr_x11_internal.h"

#include <stdlib.h>
#include <string.h>
#include <xcb/randr.h>

enum { MAX_CRTCS = 32, CUSTOM_MAX_W = 3840, CUSTOM_MAX_H = 2160, MIN_SMOOTH_MHZ = 50000 };

typedef struct {
    xcb_connection_t *c;
    xcb_screen_t     *screen;
    xcb_randr_get_screen_resources_current_reply_t *res;
    xcb_randr_output_t output;
    xcb_randr_crtc_t   crtc;
    xcb_randr_get_output_info_reply_t *oi;
    xcb_randr_get_crtc_info_reply_t   *ci;
    bool has_transforms;
    bool sideways;
} target_t;

static void target_close(target_t *t) {
    free(t->ci);
    free(t->oi);
    free(t->res);
    if (t->c) xcb_disconnect(t->c);
    memset(t, 0, sizeof(*t));
}

static bool target_open(target_t *t, const char *id) {
    memset(t, 0, sizeof(*t));
    t->c = tr_x11_connect(&t->screen);
    if (!t->c) return false;
    const xcb_query_extension_reply_t *ext = xcb_get_extension_data(t->c, &xcb_randr_id);
    if (!ext || !ext->present) goto fail;
    xcb_randr_query_version_reply_t *v =
        xcb_randr_query_version_reply(t->c, xcb_randr_query_version(t->c, 1, 5), NULL);
    bool ok = v && (v->major_version > 1 || v->minor_version >= 3);
    free(v);
    if (!ok) goto fail;
    t->res = xcb_randr_get_screen_resources_current_reply(
        t->c, xcb_randr_get_screen_resources_current(t->c, t->screen->root), NULL);
    if (!t->res) goto fail;

    const xcb_randr_output_t *outs = xcb_randr_get_screen_resources_current_outputs(t->res);
    int n = xcb_randr_get_screen_resources_current_outputs_length(t->res);
    for (int i = 0; i < n && !t->oi; ++i) {
        xcb_randr_get_output_info_reply_t *oi = xcb_randr_get_output_info_reply(
            t->c, xcb_randr_get_output_info(t->c, outs[i], t->res->config_timestamp), NULL);
        if (oi && oi->crtc != XCB_NONE &&
            strlen(id) == (size_t)xcb_randr_get_output_info_name_length(oi) &&
            memcmp(id, xcb_randr_get_output_info_name(oi), strlen(id)) == 0) {
            t->oi = oi;
            t->output = outs[i];
            t->crtc = oi->crtc;
        } else {
            free(oi);
        }
    }
    if (!t->oi) goto fail;
    t->ci = xcb_randr_get_crtc_info_reply(
        t->c, xcb_randr_get_crtc_info(t->c, t->crtc, t->res->config_timestamp), NULL);
    if (!t->ci || t->ci->mode == XCB_NONE) goto fail;
    t->sideways = (t->ci->rotation &
                   (XCB_RANDR_ROTATION_ROTATE_90 | XCB_RANDR_ROTATION_ROTATE_270)) != 0;
    xcb_randr_get_crtc_transform_reply_t *tr = xcb_randr_get_crtc_transform_reply(
        t->c, xcb_randr_get_crtc_transform(t->c, t->crtc), NULL);
    t->has_transforms = tr && tr->has_transforms;
    free(tr);
    return true;
fail:
    target_close(t);
    return false;
}

static int32_t mode_mhz(const xcb_randr_mode_info_t *m) {
    uint64_t total = (uint64_t)m->htotal * m->vtotal;
    return total ? (int32_t)(((uint64_t)m->dot_clock * 1000u + total / 2u) / total) : 0;
}

/* NULL unless the id is one of this output's progressive modes. */
static const xcb_randr_mode_info_t *find_mode(const target_t *t, xcb_randr_mode_t id) {
    const xcb_randr_mode_info_t *m = xcb_randr_get_screen_resources_current_modes(t->res);
    int n = xcb_randr_get_screen_resources_current_modes_length(t->res);
    for (int i = 0; i < n; ++i) {
        if (m[i].id == id) {
            uint32_t odd = XCB_RANDR_MODE_FLAG_INTERLACE | XCB_RANDR_MODE_FLAG_DOUBLE_SCAN;
            return (m[i].mode_flags & odd) ? NULL : &m[i];
        }
    }
    return NULL;
}

static void mode_size(const target_t *t, const xcb_randr_mode_info_t *m, int32_t *w, int32_t *h) {
    *w = t->sideways ? m->height : m->width;
    *h = t->sideways ? m->width : m->height;
}

bool tr_x11_outmode_info(const char *id, int32_t want_mhz, tr_outmode_info_t *out) {
    memset(out, 0, sizeof(*out));
    target_t t;
    if (!target_open(&t, id)) return false;
    const xcb_randr_mode_info_t *cur = find_mode(&t, t.ci->mode);
    if (!cur) {
        target_close(&t);
        return false;
    }
    int32_t w, h;
    mode_size(&t, cur, &w, &h);
    out->cur = (tr_outmode_t){.width = t.ci->width, .height = t.ci->height, .mhz = mode_mhz(cur)};
    out->rescaled = out->cur.width != w || out->cur.height != h;
    out->cur.custom = out->rescaled;
    if (want_mhz <= 0) want_mhz = out->cur.mhz;

    const xcb_randr_mode_t *ids = xcb_randr_get_output_info_modes(t.oi);
    int n = xcb_randr_get_output_info_modes_length(t.oi);
    for (int i = 0; i < n; ++i) {
        const xcb_randr_mode_info_t *m = find_mode(&t, ids[i]);
        if (!m) continue;
        mode_size(&t, m, &w, &h);
        tr_outmode_add(out, w, h, mode_mhz(m), want_mhz);
    }
    tr_outmode_sort(out);

    xcb_randr_get_screen_size_range_reply_t *r = xcb_randr_get_screen_size_range_reply(
        t.c, xcb_randr_get_screen_size_range(t.c, t.screen->root), NULL);
    if (r && t.has_transforms && !t.sideways) {
        out->custom = true;
        out->max_width = r->max_width < CUSTOM_MAX_W ? r->max_width : CUSTOM_MAX_W;
        out->max_height = r->max_height < CUSTOM_MAX_H ? r->max_height : CUSTOM_MAX_H;
        /* A slow mode (4K at 30 Hz, say) looks worse than the same size squeezed at full speed. */
        for (int i = 0; i < out->count; ++i) {
            tr_outmode_t *m = &out->modes[i];
            if (m->mhz < MIN_SMOOTH_MHZ && want_mhz >= MIN_SMOOTH_MHZ &&
                m->width <= out->max_width && m->height <= out->max_height) {
                m->custom = true;
                m->mhz = want_mhz;
            }
        }
    }
    free(r);
    target_close(&t);
    return true;
}

/* ---- applying ---- */

typedef struct {
    xcb_randr_crtc_t crtc;
    xcb_randr_get_crtc_info_reply_t *ci;
    int32_t x, y, w, h;
} other_t;

static bool set_size(const target_t *t, int32_t w, int32_t h, double mm_per_px) {
    xcb_generic_error_t *err = xcb_request_check(
        t->c, xcb_randr_set_screen_size_checked(t->c, t->screen->root, (uint16_t)w, (uint16_t)h,
                                                (uint32_t)(w * mm_per_px + 0.5),
                                                (uint32_t)(h * mm_per_px + 0.5)));
    bool ok = err == NULL;
    free(err);
    return ok;
}

static bool set_transform(const target_t *t, double sx, double sy) {
    if (!t->has_transforms) return sx == 1.0 && sy == 1.0;
    bool plain = sx == 1.0 && sy == 1.0;
    /* Round down: the server rounds the covered area up, so this lands on the exact size. */
    xcb_render_transform_t m = {
        .matrix11 = (xcb_render_fixed_t)(sx * 65536.0),
        .matrix22 = (xcb_render_fixed_t)(sy * 65536.0),
        .matrix33 = 65536,
    };
    const char *filter = plain ? "nearest" : "bilinear";
    xcb_generic_error_t *err = xcb_request_check(
        t->c, xcb_randr_set_crtc_transform_checked(t->c, t->crtc, m, (uint16_t)strlen(filter),
                                                   filter, 0, NULL));
    bool ok = err == NULL;
    free(err);
    return ok;
}

static bool set_crtc(const target_t *t, xcb_randr_crtc_t crtc,
                     const xcb_randr_get_crtc_info_reply_t *ci,
                     int32_t x, int32_t y, xcb_randr_mode_t mode) {
    xcb_randr_set_crtc_config_reply_t *r = xcb_randr_set_crtc_config_reply(
        t->c, xcb_randr_set_crtc_config(t->c, crtc, XCB_CURRENT_TIME, t->res->config_timestamp,
                                        (int16_t)x, (int16_t)y, mode, ci->rotation,
                                        (uint32_t)xcb_randr_get_crtc_info_outputs_length(ci),
                                        xcb_randr_get_crtc_info_outputs(ci)), NULL);
    bool ok = r && r->status == XCB_RANDR_SET_CONFIG_SUCCESS;
    free(r);
    return ok;
}

static xcb_randr_mode_t closest_mode(const target_t *t, int32_t w, int32_t h, int32_t mhz) {
    const xcb_randr_mode_t *ids = xcb_randr_get_output_info_modes(t->oi);
    int n = xcb_randr_get_output_info_modes_length(t->oi);
    xcb_randr_mode_t best = XCB_NONE;
    int32_t best_off = INT32_MAX;
    for (int i = 0; i < n; ++i) {
        const xcb_randr_mode_info_t *m = find_mode(t, ids[i]);
        if (!m) continue;
        int32_t mw, mh;
        mode_size(t, m, &mw, &mh);
        if (mw != w || mh != h) continue;
        int32_t off = abs(mode_mhz(m) - mhz);
        if (off < best_off) {
            best_off = off;
            best = ids[i];
        }
    }
    return best;
}

/* size: what the desktop becomes. mode: the monitor's own mode, equal to size unless custom. */
bool tr_x11_outmode_apply(const char *id, const tr_outmode_t *size, const tr_outmode_t *mode) {
    target_t t;
    if (!target_open(&t, id)) return false;
    bool ok = false;
    other_t others[MAX_CRTCS];
    int n_others = 0;
    const int32_t old_x = t.ci->x, old_y = t.ci->y, old_w = t.ci->width, old_h = t.ci->height;
    const int32_t dw = size->width - old_w, dh = size->height - old_h;

    /* Nobody else sees the half-done layout. The server lets go if we die. */
    xcb_grab_server(t.c);
    xcb_randr_mode_t want = closest_mode(&t, mode->width, mode->height, mode->mhz);
    const xcb_randr_mode_info_t *old_mode = find_mode(&t, t.ci->mode);
    xcb_get_geometry_reply_t *g =
        xcb_get_geometry_reply(t.c, xcb_get_geometry(t.c, t.screen->root), NULL);
    if (want == XCB_NONE || !old_mode || !g) goto done;

    int32_t final_w = old_x + size->width, final_h = old_y + size->height;
    const xcb_randr_crtc_t *crtcs = xcb_randr_get_screen_resources_current_crtcs(t.res);
    int n_crtcs = xcb_randr_get_screen_resources_current_crtcs_length(t.res);
    for (int i = 0; i < n_crtcs && n_others < MAX_CRTCS; ++i) {
        if (crtcs[i] == t.crtc) continue;
        xcb_randr_get_crtc_info_reply_t *ci = xcb_randr_get_crtc_info_reply(
            t.c, xcb_randr_get_crtc_info(t.c, crtcs[i], t.res->config_timestamp), NULL);
        if (!ci || ci->mode == XCB_NONE) {
            free(ci);
            continue;
        }
        other_t *o = &others[n_others++];
        *o = (other_t){.crtc = crtcs[i], .ci = ci, .x = ci->x, .y = ci->y,
                       .w = ci->width, .h = ci->height};
        /* Monitors to the right or below keep touching this one. */
        if (o->x >= old_x + old_w) o->x += dw;
        else if (o->y >= old_y + old_h) o->y += dh;
        if (o->x + o->w > final_w) final_w = o->x + o->w;
        if (o->y + o->h > final_h) final_h = o->y + o->h;
    }

    /* The screen must hold every monitor at each step: grow, change, then shrink. */
    double mm = t.screen->width_in_millimeters && t.screen->width_in_pixels
                    ? (double)t.screen->width_in_millimeters / t.screen->width_in_pixels
                    : 25.4 / 96.0;
    int32_t mid_w = g->width > final_w ? g->width : final_w;
    int32_t mid_h = g->height > final_h ? g->height : final_h;
    if ((mid_w != g->width || mid_h != g->height) && !set_size(&t, mid_w, mid_h, mm)) goto done;

    ok = set_transform(&t, (double)size->width / mode->width, (double)size->height / mode->height) &&
         set_crtc(&t, t.crtc, t.ci, old_x, old_y, want);
    if (!ok) {
        int32_t mw, mh;
        mode_size(&t, old_mode, &mw, &mh);
        (void)set_transform(&t, (double)old_w / mw, (double)old_h / mh);
        (void)set_crtc(&t, t.crtc, t.ci, old_x, old_y, t.ci->mode);
        if (mid_w != g->width || mid_h != g->height) {
            (void)set_size(&t, g->width, g->height, mm);
        }
        goto done;
    }
    for (int i = 0; i < n_others; ++i) {
        const other_t *o = &others[i];
        if (o->x != o->ci->x || o->y != o->ci->y) {
            (void)set_crtc(&t, o->crtc, o->ci, o->x, o->y, o->ci->mode);
        }
    }
    if (mid_w != final_w || mid_h != final_h) (void)set_size(&t, final_w, final_h, mm);
done:
    xcb_ungrab_server(t.c);
    free(xcb_get_input_focus_reply(t.c, xcb_get_input_focus(t.c), NULL));
    for (int i = 0; i < n_others; ++i) free(others[i].ci);
    free(g);
    target_close(&t);
    return ok;
}
