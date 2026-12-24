#pragma once

/*
 * Resolution of a real monitor (not a virtual display): list, change and put back.
 * Works on X11 (RandR) and KDE Plasma (kscreen-doctor). The original resolution is written
 * to disk before the first change, so it is also put back after a crash or a reboot.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

enum { TR_OUTMODE_MAX = 64, TR_OUTMODE_MIN_W = 640, TR_OUTMODE_MIN_H = 480 };

typedef struct {
    int32_t width;      /* as seen on the desktop, i.e. after rotation */
    int32_t height;
    int32_t mhz;        /* refresh in mHz, 0 = unknown */
    bool    custom;     /* not a mode the monitor offers: squeezed to fit it */
} tr_outmode_t;

typedef struct {
    tr_outmode_t cur;
    bool         rescaled;  /* the desktop is already squeezed to fit the monitor */
    tr_outmode_t modes[TR_OUTMODE_MAX]; /* one per size, largest first */
    int          count;
    bool         custom;    /* sizes outside the list work too, up to max */
    int32_t      max_width;
    int32_t      max_height;
} tr_outmode_info_t;

typedef enum {
    TR_OUTMODE_OK          = 0,
    TR_OUTMODE_FAILED      = -1,
    TR_OUTMODE_UNSUPPORTED = -2, /* this size, or this monitor, cannot be changed */
} tr_outmode_result_t;

bool tr_outmode_supported(void);
bool tr_outmode_info(const char *id, tr_outmode_info_t *out);
tr_outmode_result_t tr_outmode_set(const char *id, int32_t width, int32_t height);
tr_outmode_result_t tr_outmode_restore(const char *id);

/* True while this monitor (NULL: any monitor) is on a resolution we chose. */
bool tr_outmode_changed(const char *id);

/* Put every monitor back, except where someone has since picked another resolution.
 * Monitors that cannot be reached now stay on record for the next call. */
void tr_outmode_restore_all(void);

/* ---- shared with the backends ---- */

/* Adds a mode, keeping for each size the one whose refresh is closest to want_mhz. */
static inline void tr_outmode_add(tr_outmode_info_t *info, int32_t w, int32_t h,
                                  int32_t mhz, int32_t want_mhz) {
    if (w < TR_OUTMODE_MIN_W || h < TR_OUTMODE_MIN_H) return;
    for (int i = 0; i < info->count; ++i) {
        tr_outmode_t *m = &info->modes[i];
        if (m->width == w && m->height == h) {
            if (abs(mhz - want_mhz) < abs(m->mhz - want_mhz)) m->mhz = mhz;
            return;
        }
    }
    if (info->count < TR_OUTMODE_MAX) {
        info->modes[info->count++] = (tr_outmode_t){.width = w, .height = h, .mhz = mhz};
    }
}

static inline int tr_outmode_by_size(const void *a, const void *b) {
    const tr_outmode_t *x = (const tr_outmode_t *)a, *y = (const tr_outmode_t *)b;
    int64_t ax = (int64_t)x->width * x->height, ay = (int64_t)y->width * y->height;
    if (ax != ay) return ax < ay ? 1 : -1;
    return y->width - x->width;
}

static inline void tr_outmode_sort(tr_outmode_info_t *info) {
    qsort(info->modes, (size_t)info->count, sizeof(info->modes[0]), tr_outmode_by_size);
}
