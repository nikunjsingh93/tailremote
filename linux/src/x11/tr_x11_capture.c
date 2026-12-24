#include "tr_x11_internal.h"

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <unistd.h>
#include <xcb/damage.h>
#include <xcb/randr.h>
#include <xcb/shm.h>
#include <xcb/xfixes.h>

enum {
    TR_X11_SLOTS        = 3,
    TR_X11_SETTLE_STEPS = 6,
};

static const int k_settle_ms[TR_X11_SETTLE_STEPS] = {35, 50, 70, 95, 120, 150};

typedef struct {
    int            shmid;
    uint8_t       *data;
    size_t         size;
    xcb_shm_seg_t  seg;
} shm_slot_t;

struct tr_x11_capture {
    char         display_id[64];
    tr_frame_cb  on_frame;
    void        *userdata;
    atomic_int   fps;
    atomic_bool  show_cursor;
    atomic_bool  stop;
    atomic_bool  settle_req;
    atomic_bool  force_req;
    int          wake_fd;
    pthread_t    thread;
    bool         thread_started;

    /* Capture thread only */
    xcb_connection_t    *c;
    xcb_screen_t        *screen;
    xcb_damage_damage_t  damage;
    uint8_t              damage_event;
    uint8_t              randr_event;
    bool                 has_xfixes;
    tr_display_t         mon;
    int                  cap_idx;
    int16_t              cursor_x, cursor_y;
    uint32_t             cursor_serial;

    /* Slots are written by the capture thread and read by the encode worker. A slot is
     * never written while it is worker_idx, nor while it is the pending mb_idx. */
    shm_slot_t   slots[TR_X11_SLOTS];
    uint32_t     width, height, stride;

    pthread_t       worker;
    pthread_mutex_t mu;
    pthread_cond_t  cv;
    bool            mb_stop, mb_has_new, mb_settle;
    int             mb_idx, worker_idx;
    int64_t         mb_pts;
};

/* ---- encode worker (latest-frame mailbox) ---- */

static void *worker_main(void *arg) {
    tr_x11_capture_t *cap = (tr_x11_capture_t *)arg;
    pthread_mutex_lock(&cap->mu);
    for (;;) {
        while (!cap->mb_stop && !cap->mb_has_new) {
            pthread_cond_wait(&cap->cv, &cap->mu);
        }
        if (cap->mb_stop) {
            break;
        }
        tr_frame_t f;
        memset(&f, 0, sizeof(f));
        f.width      = cap->width;
        f.height     = cap->height;
        f.stride     = cap->stride;
        f.drm_format = TR_DRM_FORMAT_XRGB8888;
        f.dmabuf_fd  = -1;
        f.shm_data   = cap->slots[cap->mb_idx].data;
        f.shm_size   = (size_t)cap->stride * cap->height;
        f.pts_us     = cap->mb_pts;
        f.is_settle  = cap->mb_settle;
        cap->worker_idx = cap->mb_idx;
        cap->mb_has_new = false;
        pthread_mutex_unlock(&cap->mu);

        cap->on_frame(&f, cap->userdata);

        pthread_mutex_lock(&cap->mu);
        cap->worker_idx = -1;
        pthread_cond_broadcast(&cap->cv);
    }
    pthread_mutex_unlock(&cap->mu);
    return NULL;
}

/* Drops any pending frame and waits until the worker holds no slot. */
static void quiesce_worker(tr_x11_capture_t *cap) {
    pthread_mutex_lock(&cap->mu);
    cap->mb_has_new = false;
    cap->mb_idx = -1;
    while (cap->worker_idx >= 0) {
        pthread_cond_wait(&cap->cv, &cap->mu);
    }
    pthread_mutex_unlock(&cap->mu);
}

/* ---- shared memory ---- */

static void slots_free(tr_x11_capture_t *cap) {
    for (int i = 0; i < TR_X11_SLOTS; ++i) {
        shm_slot_t *s = &cap->slots[i];
        if (s->seg && cap->c) {
            xcb_shm_detach(cap->c, s->seg);
        }
        if (s->data) {
            shmdt(s->data);
        }
        memset(s, 0, sizeof(*s));
        s->shmid = -1;
    }
    if (cap->c) {
        xcb_flush(cap->c);
    }
}

static bool slots_alloc(tr_x11_capture_t *cap, uint32_t w, uint32_t h) {
    slots_free(cap);
    cap->width  = w;
    cap->height = h;
    cap->stride = w * 4u;
    size_t size = (size_t)cap->stride * h;
    for (int i = 0; i < TR_X11_SLOTS; ++i) {
        shm_slot_t *s = &cap->slots[i];
        s->shmid = shmget(IPC_PRIVATE, size, IPC_CREAT | 0600);
        if (s->shmid < 0) {
            return false;
        }
        void *p = shmat(s->shmid, NULL, 0);
        bool attached = false;
        if (p != (void *)-1) {
            s->data = (uint8_t *)p;
            s->size = size;
            xcb_shm_seg_t seg = xcb_generate_id(cap->c);
            xcb_generic_error_t *err = xcb_request_check(
                cap->c, xcb_shm_attach_checked(cap->c, seg, (uint32_t)s->shmid, 0));
            attached = (err == NULL);
            free(err);
            if (attached) {
                s->seg = seg;
            }
        }
        /* Freed automatically once both sides detach, even after a crash. */
        shmctl(s->shmid, IPC_RMID, NULL);
        if (!attached) {
            return false;
        }
    }
    cap->cap_idx = 0;
    return true;
}

/* ---- setup ---- */

static bool ext_present(xcb_connection_t *c, xcb_extension_t *id, uint8_t *first_event) {
    const xcb_query_extension_reply_t *e = xcb_get_extension_data(c, id);
    if (!e || !e->present) {
        return false;
    }
    if (first_event) {
        *first_event = e->first_event;
    }
    return true;
}

static bool root_is_xrgb8888(xcb_connection_t *c, const xcb_screen_t *screen) {
    const xcb_setup_t *setup = xcb_get_setup(c);
    if (screen->root_depth != 24 || setup->image_byte_order != XCB_IMAGE_ORDER_LSB_FIRST) {
        return false;
    }
    xcb_format_iterator_t it = xcb_setup_pixmap_formats_iterator(setup);
    for (; it.rem; xcb_format_next(&it)) {
        if (it.data->depth == 24) {
            return it.data->bits_per_pixel == 32;
        }
    }
    return false;
}

static bool open_x(tr_x11_capture_t *cap) {
    cap->c = tr_x11_connect(&cap->screen);
    if (!cap->c) {
        fprintf(stderr, "[x11] cannot connect to the X server\n");
        return false;
    }
    if (!root_is_xrgb8888(cap->c, cap->screen)) {
        fprintf(stderr, "[x11] unsupported root depth %u (need 24-bit, 32 bpp)\n",
                (unsigned)cap->screen->root_depth);
        return false;
    }
    if (!ext_present(cap->c, &xcb_shm_id, NULL)) {
        fprintf(stderr, "[x11] MIT-SHM extension missing\n");
        return false;
    }
    if (ext_present(cap->c, &xcb_xfixes_id, NULL)) {
        xcb_xfixes_query_version_reply_t *v = xcb_xfixes_query_version_reply(
            cap->c, xcb_xfixes_query_version(cap->c, 5, 0), NULL);
        cap->has_xfixes = (v != NULL);
        free(v);
    }
    if (ext_present(cap->c, &xcb_damage_id, &cap->damage_event)) {
        xcb_damage_query_version_reply_t *v = xcb_damage_query_version_reply(
            cap->c, xcb_damage_query_version(cap->c, 1, 1), NULL);
        if (v) {
            cap->damage = xcb_generate_id(cap->c);
            xcb_damage_create(cap->c, cap->damage, cap->screen->root,
                              XCB_DAMAGE_REPORT_LEVEL_NON_EMPTY);
            free(v);
        }
    }
    if (ext_present(cap->c, &xcb_randr_id, &cap->randr_event)) {
        xcb_randr_select_input(cap->c, cap->screen->root,
                               XCB_RANDR_NOTIFY_MASK_SCREEN_CHANGE |
                               XCB_RANDR_NOTIFY_MASK_CRTC_CHANGE);
    }
    if (!tr_x11_pick_monitor(cap->c, cap->screen, cap->display_id, &cap->mon) ||
        !slots_alloc(cap, (uint32_t)cap->mon.width, (uint32_t)cap->mon.height)) {
        fprintf(stderr, "[x11] cannot set up shared-memory capture\n");
        return false;
    }
    return true;
}

static void close_x(tr_x11_capture_t *cap) {
    slots_free(cap);
    if (cap->c) {
        xcb_disconnect(cap->c);
        cap->c = NULL;
    }
}

/* ---- cursor ---- */

static void blend_cursor(tr_x11_capture_t *cap, uint8_t *dst,
                         const xcb_xfixes_get_cursor_image_reply_t *cur) {
    const uint32_t *src = xcb_xfixes_get_cursor_image_cursor_image(cur);
    if (xcb_xfixes_get_cursor_image_cursor_image_length(cur) <
        (int)cur->width * (int)cur->height) {
        return;
    }
    int ox = cur->x - cur->xhot - cap->mon.x;
    int oy = cur->y - cur->yhot - cap->mon.y;
    for (int y = 0; y < cur->height; ++y) {
        int dy = oy + y;
        if (dy < 0 || dy >= (int)cap->height) {
            continue;
        }
        for (int x = 0; x < cur->width; ++x) {
            int dx = ox + x;
            if (dx < 0 || dx >= (int)cap->width) {
                continue;
            }
            uint32_t s = src[y * cur->width + x]; /* premultiplied ARGB */
            uint32_t a = s >> 24;
            if (a == 0) {
                continue;
            }
            uint8_t *d = dst + (size_t)dy * cap->stride + (size_t)dx * 4u;
            for (int k = 0; k < 3; ++k) {
                uint32_t sc = (s >> (8 * k)) & 0xFFu;
                uint32_t v = sc + (d[k] * (255u - a) + 127u) / 255u;
                d[k] = (uint8_t)(v > 255u ? 255u : v);
            }
        }
    }
}

static bool cursor_changed(tr_x11_capture_t *cap,
                           const xcb_xfixes_get_cursor_image_reply_t *cur) {
    if (cur->x == cap->cursor_x && cur->y == cap->cursor_y &&
        cur->cursor_serial == cap->cursor_serial) {
        return false;
    }
    cap->cursor_x = cur->x;
    cap->cursor_y = cur->y;
    cap->cursor_serial = cur->cursor_serial;
    return true;
}

/* ---- capture loop ---- */

static bool grab(tr_x11_capture_t *cap, bool with_cursor) {
    shm_slot_t *s = &cap->slots[cap->cap_idx];
    if (cap->damage) {
        /* Clear before reading: anything drawn during the read re-reports. */
        xcb_damage_subtract(cap->c, cap->damage, XCB_NONE, XCB_NONE);
    }
    xcb_shm_get_image_cookie_t img = xcb_shm_get_image(
        cap->c, cap->screen->root, (int16_t)cap->mon.x, (int16_t)cap->mon.y,
        (uint16_t)cap->width, (uint16_t)cap->height, ~0u,
        XCB_IMAGE_FORMAT_Z_PIXMAP, s->seg, 0);
    xcb_xfixes_get_cursor_image_cookie_t cck = {0};
    if (with_cursor) {
        cck = xcb_xfixes_get_cursor_image(cap->c);
    }
    xcb_generic_error_t *err = NULL;
    xcb_shm_get_image_reply_t *r = xcb_shm_get_image_reply(cap->c, img, &err);
    xcb_xfixes_get_cursor_image_reply_t *cur =
        with_cursor ? xcb_xfixes_get_cursor_image_reply(cap->c, cck, NULL) : NULL;
    bool ok = (r != NULL);
    if (ok && cur) {
        (void)cursor_changed(cap, cur);
        blend_cursor(cap, s->data, cur);
    }
    free(cur);
    free(err);
    free(r);
    return ok;
}

static void publish(tr_x11_capture_t *cap, int64_t pts) {
    pthread_mutex_lock(&cap->mu);
    cap->mb_idx     = cap->cap_idx;
    cap->mb_pts     = pts;
    cap->mb_settle  = false;
    cap->mb_has_new = true;
    for (int i = 0; i < TR_X11_SLOTS; ++i) {
        if (i != cap->mb_idx && i != cap->worker_idx) {
            cap->cap_idx = i;
            break;
        }
    }
    pthread_cond_broadcast(&cap->cv);
    pthread_mutex_unlock(&cap->mu);
}

static void republish_settle(tr_x11_capture_t *cap, int64_t pts) {
    pthread_mutex_lock(&cap->mu);
    if (cap->mb_idx >= 0 && !cap->mb_has_new && cap->worker_idx < 0) {
        cap->mb_settle  = true;
        cap->mb_pts     = pts;
        cap->mb_has_new = true;
        pthread_cond_broadcast(&cap->cv);
    }
    pthread_mutex_unlock(&cap->mu);
}

/* queued_only: do not read the socket, just what earlier reply waits already queued. */
static void drain_events(tr_x11_capture_t *cap, bool queued_only, bool *dirty, bool *layout) {
    xcb_generic_event_t *ev;
    while ((ev = queued_only ? xcb_poll_for_queued_event(cap->c)
                             : xcb_poll_for_event(cap->c)) != NULL) {
        uint8_t type = ev->response_type & 0x7Fu;
        if (cap->damage && type == cap->damage_event + XCB_DAMAGE_NOTIFY) {
            *dirty = true;
        } else if (cap->randr_event &&
                   (type == cap->randr_event + XCB_RANDR_SCREEN_CHANGE_NOTIFY ||
                    type == cap->randr_event + XCB_RANDR_NOTIFY)) {
            *layout = true;
        }
        free(ev);
    }
}

static bool relayout(tr_x11_capture_t *cap) {
    tr_display_t m;
    if (!tr_x11_pick_monitor(cap->c, cap->screen, cap->display_id, &m)) {
        return false;
    }
    bool resized = (uint32_t)m.width != cap->width || (uint32_t)m.height != cap->height;
    cap->mon = m;
    if (resized) {
        quiesce_worker(cap);
        return slots_alloc(cap, (uint32_t)m.width, (uint32_t)m.height);
    }
    return true;
}

static int min_timeout_ms(int cur, int64_t now, int64_t due) {
    int64_t ms = due <= now ? 0 : (due - now + 999) / 1000;
    return ms < cur ? (int)ms : cur;
}

static void capture_loop(tr_x11_capture_t *cap) {
    int64_t next_due = 0, last_emit = 0, next_awake = 0, next_cursor = 0;
    int settle_left = 0;
    bool dirty = true, layout = false, have_frame = false;
    bool has_damage = cap->damage != XCB_NONE;

    while (!atomic_load(&cap->stop)) {
        drain_events(cap, true, &dirty, &layout);

        int64_t now = tr_x11_mono_us();
        int fps = atomic_load(&cap->fps);
        int64_t interval = 1000000LL / (fps > 0 ? fps : 60);
        bool with_cursor = atomic_load(&cap->show_cursor) && cap->has_xfixes;

        int timeout = 250;
        if (layout) timeout = 0;
        if (dirty || !has_damage) timeout = min_timeout_ms(timeout, now, next_due);
        if (with_cursor) timeout = min_timeout_ms(timeout, now, next_cursor);
        if (settle_left > 0 && have_frame) {
            int64_t due = last_emit +
                          k_settle_ms[TR_X11_SETTLE_STEPS - settle_left] * 1000LL;
            timeout = min_timeout_ms(timeout, now, due);
        }

        xcb_flush(cap->c);
        struct pollfd p[2] = {
            {.fd = xcb_get_file_descriptor(cap->c), .events = POLLIN},
            {.fd = cap->wake_fd, .events = POLLIN},
        };
        if (poll(p, 2, timeout) < 0 && errno != EINTR) {
            break;
        }
        if (p[1].revents & POLLIN) {
            uint64_t v;
            ssize_t ign = read(cap->wake_fd, &v, sizeof(v));
            (void)ign;
        }
        drain_events(cap, false, &dirty, &layout);
        if (xcb_connection_has_error(cap->c)) {
            fprintf(stderr, "[x11] connection to the X server lost\n");
            break;
        }
        if (atomic_exchange(&cap->force_req, false)) {
            dirty = true;
        }

        now = tr_x11_mono_us();
        if (now >= next_awake) {
            /* Counts as user activity, so the screen does not blank under a viewer. */
            xcb_force_screen_saver(cap->c, XCB_SCREEN_SAVER_RESET);
            next_awake = now + 30000000LL;
        }
        if (layout) {
            layout = false;
            if (!relayout(cap)) {
                fprintf(stderr, "[x11] display layout change could not be applied\n");
                break;
            }
            have_frame = false;
            dirty = true;
            next_due = now;
        }
        if (atomic_exchange(&cap->settle_req, false)) {
            settle_left = TR_X11_SETTLE_STEPS;
            last_emit = now - k_settle_ms[0] * 1000LL;
        }
        if (with_cursor && !dirty && now >= next_cursor) {
            next_cursor = now + interval;
            xcb_xfixes_get_cursor_image_reply_t *cur = xcb_xfixes_get_cursor_image_reply(
                cap->c, xcb_xfixes_get_cursor_image(cap->c), NULL);
            if (cur && cursor_changed(cap, cur)) {
                dirty = true;
            }
            free(cur);
        }

        if ((dirty || !has_damage) && now >= next_due) {
            dirty = false;
            if (grab(cap, with_cursor)) {
                int64_t t = tr_x11_mono_us();
                publish(cap, t);
                have_frame = true;
                last_emit = t;
                settle_left = TR_X11_SETTLE_STEPS;
                /* Keep a steady cadence under load, but do not accumulate debt. */
                next_due = (next_due + interval > now) ? next_due + interval : now + interval;
            } else {
                /* Usually the screen changed size between events; look again shortly. */
                layout = true;
                next_due = now + 50000LL;
                usleep(20000);
            }
        } else if (settle_left > 0 && have_frame &&
                   now >= last_emit +
                              k_settle_ms[TR_X11_SETTLE_STEPS - settle_left] * 1000LL) {
            republish_settle(cap, now);
            settle_left--;
            last_emit = now;
        }
    }
}

static void *capture_main(void *arg) {
    tr_x11_capture_t *cap = (tr_x11_capture_t *)arg;
    if (open_x(cap)) {
        if (pthread_create(&cap->worker, NULL, worker_main, cap) == 0) {
            capture_loop(cap);
            pthread_mutex_lock(&cap->mu);
            cap->mb_stop = true;
            pthread_cond_broadcast(&cap->cv);
            pthread_mutex_unlock(&cap->mu);
            pthread_join(cap->worker, NULL);
        }
    }
    close_x(cap);
    return NULL;
}

static void wake(tr_x11_capture_t *cap) {
    uint64_t one = 1;
    ssize_t ign = write(cap->wake_fd, &one, sizeof(one));
    (void)ign;
}

tr_x11_capture_t *tr_x11_capture_create(const char *display_id, int fps, bool show_cursor,
                                        tr_frame_cb on_frame, void *userdata) {
    if (!on_frame) {
        return NULL;
    }
    tr_x11_capture_t *cap = (tr_x11_capture_t *)calloc(1, sizeof(*cap));
    if (!cap) {
        return NULL;
    }
    snprintf(cap->display_id, sizeof(cap->display_id), "%s", display_id ? display_id : "");
    cap->on_frame = on_frame;
    cap->userdata = userdata;
    cap->mb_idx = -1;
    cap->worker_idx = -1;
    atomic_init(&cap->fps, fps > 0 ? fps : 60);
    atomic_init(&cap->show_cursor, show_cursor);
    atomic_init(&cap->stop, false);
    atomic_init(&cap->settle_req, false);
    atomic_init(&cap->force_req, false);
    pthread_mutex_init(&cap->mu, NULL);
    pthread_cond_init(&cap->cv, NULL);
    cap->wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (cap->wake_fd < 0 || pthread_create(&cap->thread, NULL, capture_main, cap) != 0) {
        tr_x11_capture_destroy(cap);
        return NULL;
    }
    cap->thread_started = true;
    return cap;
}

void tr_x11_capture_destroy(tr_x11_capture_t *cap) {
    if (!cap) {
        return;
    }
    if (cap->thread_started) {
        atomic_store(&cap->stop, true);
        wake(cap);
        pthread_join(cap->thread, NULL);
    }
    if (cap->wake_fd >= 0) {
        close(cap->wake_fd);
    }
    pthread_cond_destroy(&cap->cv);
    pthread_mutex_destroy(&cap->mu);
    free(cap);
}

void tr_x11_capture_set_fps(tr_x11_capture_t *cap, int fps) {
    if (cap && fps > 0) {
        atomic_store(&cap->fps, fps);
        wake(cap);
    }
}

void tr_x11_capture_set_show_cursor(tr_x11_capture_t *cap, bool show) {
    if (cap && atomic_exchange(&cap->show_cursor, show) != show) {
        atomic_store(&cap->force_req, true);
        wake(cap);
    }
}

void tr_x11_capture_request_settle(tr_x11_capture_t *cap) {
    if (cap) {
        atomic_store(&cap->settle_req, true);
        wake(cap);
    }
}
