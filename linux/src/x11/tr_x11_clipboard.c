#include "tr_x11_internal.h"

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <time.h>
#include <unistd.h>
#include <xcb/xfixes.h>

/*
 * X11 has no clipboard storage: whoever copied must stay around and hand the data over on
 * request. A single background thread owns CLIPBOARD for whatever was written last.
 */

enum {
    CLIP_MAX_BYTES   = 16 * 1024 * 1024,
    CLIP_CHUNK       = 64 * 1024,
    CLIP_TIMEOUT_MS  = 1500,
    MAX_ALIASES      = 8,
    MAX_INCR         = 8,
    INCR_TIMEOUT_US  = 10 * 1000 * 1000,
};

/* ---- shared reference-counted payload (owner thread only after hand-over) ---- */

typedef struct {
    int      refs;
    size_t   len;
    uint8_t  bytes[];
} blob_t;

static blob_t *blob_new(const void *prefix, size_t plen, const void *data, size_t len) {
    blob_t *b = (blob_t *)malloc(sizeof(*b) + plen + len);
    if (b) {
        b->refs = 1;
        b->len = plen + len;
        if (plen) memcpy(b->bytes, prefix, plen);
        if (len) memcpy(b->bytes + plen, data, len);
    }
    return b;
}

static void blob_unref(blob_t *b) {
    if (b && --b->refs == 0) {
        free(b);
    }
}

typedef struct {
    const char *target; /* static string */
    xcb_atom_t  atom;
    blob_t     *blob;
} offer_t;

typedef struct {
    int     n;
    offer_t o[MAX_ALIASES * 2];
} offers_t;

static void offers_free(offers_t *of) {
    for (int i = 0; i < of->n; ++i) {
        blob_unref(of->o[i].blob);
    }
    of->n = 0;
}

static void offers_add(offers_t *of, const char *target, blob_t *blob) {
    if (!blob || of->n >= (int)(sizeof(of->o) / sizeof(of->o[0]))) {
        return;
    }
    blob->refs++;
    of->o[of->n].target = target;
    of->o[of->n].atom = XCB_ATOM_NONE;
    of->o[of->n].blob = blob;
    of->n++;
}

static void offers_add_text(offers_t *of, blob_t *blob) {
    static const char *const k_text[] = {
        "UTF8_STRING", "text/plain;charset=utf-8", "text/plain", "STRING", "TEXT",
    };
    for (size_t i = 0; i < sizeof(k_text) / sizeof(k_text[0]); ++i) {
        offers_add(of, k_text[i], blob);
    }
}

/* ---- owner thread ---- */

typedef struct {
    bool         used;
    xcb_window_t requestor;
    xcb_atom_t   property, type;
    blob_t      *blob;
    size_t       off;
    int64_t      touched_us;
} incr_t;

static struct {
    pthread_mutex_t mu;
    pthread_cond_t  cv;
    bool            running;
    int             wake_fd;
    bool            has_pending;
    offers_t        pending;
    uint64_t        submitted, applied;
    bool            applied_ok;
} g_clip = {.mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER, .wake_fd = -1};

typedef struct {
    xcb_connection_t *c;
    xcb_window_t      win;
    xcb_atom_t        clipboard, targets, incr, timestamp;
    offers_t          cur;
    incr_t            tx[MAX_INCR];
} owner_t;

static bool own_property(owner_t *ow, xcb_window_t w, xcb_atom_t prop, xcb_atom_t type,
                         uint8_t format, uint32_t n, const void *data) {
    xcb_generic_error_t *err = xcb_request_check(
        ow->c, xcb_change_property_checked(ow->c, XCB_PROP_MODE_REPLACE, w, prop, type,
                                           format, n, data));
    bool ok = (err == NULL);
    free(err);
    return ok;
}

static void incr_end(incr_t *t) {
    blob_unref(t->blob);
    memset(t, 0, sizeof(*t));
}

static bool incr_begin(owner_t *ow, xcb_window_t w, xcb_atom_t prop, xcb_atom_t type,
                       blob_t *blob) {
    for (int i = 0; i < MAX_INCR; ++i) {
        incr_t *t = &ow->tx[i];
        if (t->used) {
            continue;
        }
        const uint32_t mask = XCB_EVENT_MASK_PROPERTY_CHANGE;
        xcb_change_window_attributes(ow->c, w, XCB_CW_EVENT_MASK, &mask);
        uint32_t size = (uint32_t)blob->len;
        if (!own_property(ow, w, prop, ow->incr, 32, 1, &size)) {
            return false;
        }
        t->used = true;
        t->requestor = w;
        t->property = prop;
        t->type = type;
        t->blob = blob;
        t->off = 0;
        t->touched_us = tr_x11_mono_us();
        blob->refs++;
        return true;
    }
    return false;
}

static void incr_step(owner_t *ow, const xcb_property_notify_event_t *ev) {
    if (ev->state != XCB_PROPERTY_DELETE) {
        return;
    }
    for (int i = 0; i < MAX_INCR; ++i) {
        incr_t *t = &ow->tx[i];
        if (!t->used || t->requestor != ev->window || t->property != ev->atom) {
            continue;
        }
        size_t left = t->blob->len - t->off;
        size_t n = left < CLIP_CHUNK ? left : CLIP_CHUNK;
        bool ok = own_property(ow, t->requestor, t->property, t->type, 8, (uint32_t)n,
                               t->blob->bytes + t->off);
        t->off += n;
        t->touched_us = tr_x11_mono_us();
        if (!ok || n == 0) { /* a zero-length chunk ends the transfer */
            incr_end(t);
        }
        return;
    }
}

static void serve_request(owner_t *ow, const xcb_selection_request_event_t *rq) {
    xcb_atom_t prop = rq->property != XCB_ATOM_NONE ? rq->property : rq->target;
    bool ok = false;

    if (rq->target == ow->targets) {
        xcb_atom_t list[MAX_ALIASES * 2 + 2];
        uint32_t n = 0;
        list[n++] = ow->targets;
        for (int i = 0; i < ow->cur.n; ++i) {
            list[n++] = ow->cur.o[i].atom;
        }
        ok = own_property(ow, rq->requestor, prop, XCB_ATOM_ATOM, 32, n, list);
    } else {
        for (int i = 0; i < ow->cur.n; ++i) {
            offer_t *o = &ow->cur.o[i];
            if (o->atom != rq->target) {
                continue;
            }
            ok = o->blob->len > CLIP_CHUNK
                     ? incr_begin(ow, rq->requestor, prop, o->atom, o->blob)
                     : own_property(ow, rq->requestor, prop, o->atom, 8,
                                    (uint32_t)o->blob->len, o->blob->bytes);
            break;
        }
    }

    union {
        xcb_selection_notify_event_t ev;
        char pad[32]; /* xcb_send_event always reads 32 bytes */
    } u;
    memset(&u, 0, sizeof(u));
    u.ev.response_type = XCB_SELECTION_NOTIFY;
    u.ev.time = rq->time;
    u.ev.requestor = rq->requestor;
    u.ev.selection = rq->selection;
    u.ev.target = rq->target;
    u.ev.property = ok ? prop : XCB_ATOM_NONE;
    xcb_send_event(ow->c, 0, rq->requestor, 0, u.pad);
    xcb_flush(ow->c);
}

static bool owner_open(owner_t *ow) {
    xcb_screen_t *screen = NULL;
    ow->c = tr_x11_connect(&screen);
    if (!ow->c) {
        return false;
    }
    ow->win = xcb_generate_id(ow->c);
    xcb_create_window(ow->c, XCB_COPY_FROM_PARENT, ow->win, screen->root, -10, -10, 1, 1, 0,
                      XCB_WINDOW_CLASS_INPUT_ONLY, XCB_COPY_FROM_PARENT, 0, NULL);
    ow->clipboard = tr_x11_atom(ow->c, "CLIPBOARD");
    ow->targets = tr_x11_atom(ow->c, "TARGETS");
    ow->incr = tr_x11_atom(ow->c, "INCR");
    return true;
}

static void owner_close(owner_t *ow) {
    for (int i = 0; i < MAX_INCR; ++i) {
        if (ow->tx[i].used) {
            incr_end(&ow->tx[i]);
        }
    }
    offers_free(&ow->cur);
    if (ow->c) {
        xcb_disconnect(ow->c);
        ow->c = NULL;
    }
}

static bool owner_take(owner_t *ow, offers_t *next) {
    offers_free(&ow->cur);
    ow->cur = *next;
    memset(next, 0, sizeof(*next));
    if (!ow->c && !owner_open(ow)) {
        return false;
    }
    for (int i = 0; i < ow->cur.n; ++i) {
        ow->cur.o[i].atom = tr_x11_atom(ow->c, ow->cur.o[i].target);
    }
    xcb_set_selection_owner(ow->c, ow->win, ow->clipboard, XCB_CURRENT_TIME);
    xcb_get_selection_owner_reply_t *r = xcb_get_selection_owner_reply(
        ow->c, xcb_get_selection_owner(ow->c, ow->clipboard), NULL);
    bool ok = r && r->owner == ow->win;
    free(r);
    return ok;
}

static void *owner_main(void *arg) {
    (void)arg;
    owner_t ow;
    memset(&ow, 0, sizeof(ow));
    for (;;) {
        pthread_mutex_lock(&g_clip.mu);
        bool take = g_clip.has_pending;
        offers_t next;
        memset(&next, 0, sizeof(next));
        uint64_t seq = g_clip.submitted;
        if (take) {
            next = g_clip.pending;
            memset(&g_clip.pending, 0, sizeof(g_clip.pending));
            g_clip.has_pending = false;
        }
        pthread_mutex_unlock(&g_clip.mu);

        if (take) {
            bool ok = owner_take(&ow, &next);
            pthread_mutex_lock(&g_clip.mu);
            g_clip.applied = seq;
            g_clip.applied_ok = ok;
            pthread_cond_broadcast(&g_clip.cv);
            pthread_mutex_unlock(&g_clip.mu);
        }

        xcb_generic_event_t *ev;
        while (ow.c && (ev = xcb_poll_for_event(ow.c)) != NULL) {
            switch (ev->response_type & 0x7Fu) {
            case XCB_SELECTION_REQUEST:
                serve_request(&ow, (const xcb_selection_request_event_t *)ev);
                break;
            case XCB_SELECTION_CLEAR:
                offers_free(&ow.cur); /* somebody else copied something */
                break;
            case XCB_PROPERTY_NOTIFY:
                incr_step(&ow, (const xcb_property_notify_event_t *)ev);
                break;
            default:
                break;
            }
            free(ev);
        }
        if (ow.c && xcb_connection_has_error(ow.c)) {
            owner_close(&ow); /* reconnects on the next write */
        }

        int64_t now = tr_x11_mono_us();
        bool busy = false;
        for (int i = 0; i < MAX_INCR; ++i) {
            if (ow.tx[i].used && now - ow.tx[i].touched_us > INCR_TIMEOUT_US) {
                incr_end(&ow.tx[i]);
            }
            busy = busy || ow.tx[i].used;
        }

        struct pollfd p[2] = {
            {.fd = g_clip.wake_fd, .events = POLLIN},
            {.fd = ow.c ? xcb_get_file_descriptor(ow.c) : -1, .events = POLLIN},
        };
        if (ow.c) {
            xcb_flush(ow.c);
        }
        (void)poll(p, 2, busy ? 1000 : -1);
        if (p[0].revents & POLLIN) {
            uint64_t v;
            ssize_t ign = read(g_clip.wake_fd, &v, sizeof(v));
            (void)ign;
        }
    }
    return NULL;
}

static void deadline_in_ms(struct timespec *ts, int ms) {
    clock_gettime(CLOCK_REALTIME, ts);
    ts->tv_sec += ms / 1000;
    ts->tv_nsec += (long)(ms % 1000) * 1000000L;
    if (ts->tv_nsec >= 1000000000L) {
        ts->tv_sec++;
        ts->tv_nsec -= 1000000000L;
    }
}

static bool ensure_owner_locked(void) {
    if (g_clip.running) {
        return true;
    }
    if (g_clip.wake_fd < 0) {
        g_clip.wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
        if (g_clip.wake_fd < 0) {
            return false;
        }
    }
    pthread_t th;
    if (pthread_create(&th, NULL, owner_main, NULL) != 0) {
        return false;
    }
    pthread_detach(th);
    g_clip.running = true;
    return true;
}

static void build_uri_offers(offers_t *of, const uint8_t *data, size_t len) {
    blob_t *plain = blob_new(NULL, 0, data, len);
    offers_add(of, "text/uri-list", plain);
    offers_add_text(of, plain);
    blob_unref(plain);

    /* What Thunar, Nautilus and Nemo look for: "copy", then one URI per line. */
    uint8_t *lines = (uint8_t *)malloc(len + 1u);
    if (lines) {
        size_t n = 0;
        for (size_t i = 0; i < len; ++i) {
            if (data[i] != '\r') {
                lines[n++] = data[i];
            }
        }
        while (n > 0 && lines[n - 1] == '\n') {
            n--;
        }
        blob_t *b = blob_new("copy\n", 5, lines, n);
        offers_add(of, "x-special/gnome-copied-files", b);
        blob_unref(b);
        free(lines);
    }
}

int tr_x11_clipboard_write(const char *mime, const uint8_t *data, size_t len,
                           const char *alt_text, size_t alt_len) {
    if ((!data && len > 0) || len > CLIP_MAX_BYTES || alt_len > CLIP_MAX_BYTES) {
        return -1;
    }
    offers_t of;
    memset(&of, 0, sizeof(of));
    if (!mime || !mime[0] || strncmp(mime, "text/plain", 10) == 0) {
        blob_t *b = blob_new(NULL, 0, data, len);
        offers_add_text(&of, b);
        blob_unref(b);
    } else if (strcmp(mime, "text/uri-list") == 0) {
        build_uri_offers(&of, data, len);
    } else {
        static const char *const k_types[] = {
            "text/html", "image/png", "image/jpeg", "image/gif", "image/webp", "image/bmp",
        };
        for (size_t i = 0; i < sizeof(k_types) / sizeof(k_types[0]); ++i) {
            if (strcmp(mime, k_types[i]) == 0) {
                blob_t *b = blob_new(NULL, 0, data, len);
                offers_add(&of, k_types[i], b);
                blob_unref(b);
            }
        }
        if (alt_text && alt_len > 0) {
            blob_t *b = blob_new(NULL, 0, alt_text, alt_len);
            offers_add_text(&of, b);
            blob_unref(b);
        }
    }
    if (of.n == 0) {
        return -1;
    }

    pthread_mutex_lock(&g_clip.mu);
    if (!ensure_owner_locked()) {
        pthread_mutex_unlock(&g_clip.mu);
        offers_free(&of);
        return -1;
    }
    offers_free(&g_clip.pending);
    g_clip.pending = of;
    g_clip.has_pending = true;
    uint64_t seq = ++g_clip.submitted;
    uint64_t one = 1;
    ssize_t ign = write(g_clip.wake_fd, &one, sizeof(one));
    (void)ign;

    struct timespec ts;
    deadline_in_ms(&ts, CLIP_TIMEOUT_MS);
    int rc = 0;
    while (g_clip.applied < seq && rc == 0) {
        rc = pthread_cond_timedwait(&g_clip.cv, &g_clip.mu, &ts);
    }
    bool ok = g_clip.applied >= seq && g_clip.applied_ok;
    pthread_mutex_unlock(&g_clip.mu);
    return ok ? 0 : -1;
}

/* ---- reading ---- */

typedef struct {
    xcb_connection_t *c;
    xcb_window_t      win;
    xcb_atom_t        clipboard, prop, incr;
} reader_t;

/* Waits for an event of the given type; frees all others. */
static xcb_generic_event_t *wait_event(reader_t *rd, uint8_t type, int64_t deadline_us) {
    for (;;) {
        xcb_generic_event_t *ev;
        while ((ev = xcb_poll_for_event(rd->c)) != NULL) {
            if ((ev->response_type & 0x7Fu) == type) {
                return ev;
            }
            free(ev);
        }
        int64_t left = deadline_us - tr_x11_mono_us();
        if (left <= 0 || xcb_connection_has_error(rd->c)) {
            return NULL;
        }
        struct pollfd p = {.fd = xcb_get_file_descriptor(rd->c), .events = POLLIN};
        if (poll(&p, 1, (int)(left / 1000) + 1) < 0 && errno != EINTR) {
            return NULL;
        }
    }
}

/* Reads and deletes the transfer property. */
static bool take_property(reader_t *rd, xcb_atom_t *type, uint8_t **buf, size_t *len) {
    *buf = NULL;
    *len = 0;
    xcb_get_property_reply_t *r = xcb_get_property_reply(
        rd->c, xcb_get_property(rd->c, 1, rd->win, rd->prop, XCB_GET_PROPERTY_TYPE_ANY, 0,
                                CLIP_MAX_BYTES / 4), NULL);
    if (!r) {
        return false;
    }
    *type = r->type;
    size_t n = (size_t)xcb_get_property_value_length(r);
    bool ok = r->bytes_after == 0;
    if (ok) {
        *buf = (uint8_t *)malloc(n + 1u);
        ok = (*buf != NULL);
        if (ok) {
            memcpy(*buf, xcb_get_property_value(r), n);
            (*buf)[n] = '\0';
            *len = n;
        }
    }
    free(r);
    return ok;
}

static bool convert(reader_t *rd, xcb_atom_t target, uint8_t **out, size_t *out_len) {
    *out = NULL;
    *out_len = 0;
    xcb_delete_property(rd->c, rd->win, rd->prop);
    xcb_convert_selection(rd->c, rd->win, rd->clipboard, target, rd->prop, XCB_CURRENT_TIME);
    xcb_flush(rd->c);

    int64_t deadline = tr_x11_mono_us() + CLIP_TIMEOUT_MS * 1000LL;
    xcb_selection_notify_event_t *sn =
        (xcb_selection_notify_event_t *)wait_event(rd, XCB_SELECTION_NOTIFY, deadline);
    bool ok = sn && sn->property != XCB_ATOM_NONE;
    free(sn);
    if (!ok) {
        return false;
    }

    xcb_atom_t type = XCB_ATOM_NONE;
    uint8_t *buf = NULL;
    size_t len = 0;
    if (!take_property(rd, &type, &buf, &len)) {
        return false;
    }
    if (type != rd->incr) {
        *out = buf;
        *out_len = len;
        return true;
    }

    /* Large transfer: each delete above/below asks the owner for the next chunk. */
    free(buf);
    uint8_t *all = NULL;
    size_t total = 0;
    for (;;) {
        xcb_flush(rd->c);
        deadline = tr_x11_mono_us() + CLIP_TIMEOUT_MS * 1000LL;
        xcb_property_notify_event_t *pn =
            (xcb_property_notify_event_t *)wait_event(rd, XCB_PROPERTY_NOTIFY, deadline);
        if (!pn) {
            break;
        }
        bool fresh = pn->atom == rd->prop && pn->state == XCB_PROPERTY_NEW_VALUE;
        free(pn);
        if (!fresh) {
            continue;
        }
        if (!take_property(rd, &type, &buf, &len)) {
            break;
        }
        if (type == rd->incr) { /* late notify for the INCR marker itself */
            free(buf);
            continue;
        }
        if (type == XCB_ATOM_NONE) { /* already consumed */
            free(buf);
            continue;
        }
        if (len == 0) {
            free(buf);
            if (!all) {
                all = (uint8_t *)calloc(1, 1);
            }
            *out = all;
            *out_len = total;
            return all != NULL;
        }
        uint8_t *grown =
            total + len <= CLIP_MAX_BYTES ? (uint8_t *)realloc(all, total + len + 1u) : NULL;
        if (!grown) {
            free(buf);
            break;
        }
        all = grown;
        memcpy(all + total, buf, len);
        total += len;
        all[total] = '\0';
        free(buf);
    }
    free(all);
    return false;
}

static bool has_atom(const xcb_atom_t *list, size_t n, xcb_atom_t a) {
    for (size_t i = 0; i < n; ++i) {
        if (list[i] == a) {
            return true;
        }
    }
    return false;
}

static int read_with(reader_t *rd, char *mime_out, size_t mime_cap,
                     uint8_t **data_out, size_t *len_out) {
    uint8_t *raw = NULL;
    size_t raw_len = 0;
    xcb_atom_t *targets = NULL;
    size_t count = 0;
    if (convert(rd, tr_x11_atom(rd->c, "TARGETS"), &raw, &raw_len)) {
        targets = (xcb_atom_t *)(void *)raw;
        count = raw_len / sizeof(xcb_atom_t);
    }
    if (has_atom(targets, count, tr_x11_atom(rd->c, "x-kde-passwordManagerHint"))) {
        free(raw);
        return -1;
    }

    const char *hint = (mime_out && mime_cap > 0 && mime_out[0]) ? mime_out : NULL;
    const char *k_order[] = {hint, "UTF8_STRING", "text/plain;charset=utf-8", "text/plain",
                             "image/png", "STRING"};
    char chosen[128] = "";
    for (size_t i = 0; i < sizeof(k_order) / sizeof(k_order[0]) && !chosen[0]; ++i) {
        if (k_order[i] && has_atom(targets, count, tr_x11_atom(rd->c, k_order[i]))) {
            snprintf(chosen, sizeof(chosen), "%s", k_order[i]);
        }
    }
    free(raw);
    if (!chosen[0]) {
        snprintf(chosen, sizeof(chosen), "UTF8_STRING");
    }
    if (!convert(rd, tr_x11_atom(rd->c, chosen), data_out, len_out)) {
        return -1;
    }
    if (mime_out && mime_cap > 0) {
        bool text = strcmp(chosen, "UTF8_STRING") == 0 || strcmp(chosen, "STRING") == 0 ||
                    strcmp(chosen, "text/plain") == 0;
        snprintf(mime_out, mime_cap, "%s", text ? "text/plain;charset=utf-8" : chosen);
    }
    return 0;
}

int tr_x11_clipboard_read(char *mime_out, size_t mime_cap, uint8_t **data_out, size_t *len_out) {
    if (!data_out || !len_out) {
        return -1;
    }
    *data_out = NULL;
    *len_out = 0;

    xcb_screen_t *screen = NULL;
    reader_t rd;
    memset(&rd, 0, sizeof(rd));
    rd.c = tr_x11_connect(&screen);
    if (!rd.c) {
        return -1;
    }
    rd.win = xcb_generate_id(rd.c);
    const uint32_t mask = XCB_EVENT_MASK_PROPERTY_CHANGE;
    xcb_create_window(rd.c, XCB_COPY_FROM_PARENT, rd.win, screen->root, -10, -10, 1, 1, 0,
                      XCB_WINDOW_CLASS_INPUT_ONLY, XCB_COPY_FROM_PARENT,
                      XCB_CW_EVENT_MASK, &mask);
    rd.clipboard = tr_x11_atom(rd.c, "CLIPBOARD");
    rd.prop = tr_x11_atom(rd.c, "TAILREMOTE_CLIP");
    rd.incr = tr_x11_atom(rd.c, "INCR");

    int rc = -1;
    xcb_get_selection_owner_reply_t *ow = xcb_get_selection_owner_reply(
        rd.c, xcb_get_selection_owner(rd.c, rd.clipboard), NULL);
    if (ow && ow->owner != XCB_NONE) {
        rc = read_with(&rd, mime_out, mime_cap, data_out, len_out);
    }
    free(ow);
    xcb_disconnect(rd.c);
    return rc;
}

/* ---- watching ---- */

int tr_x11_clipboard_watch(int stop_fd, void (*changed)(void *userdata, int emptied), void *userdata) {
    xcb_screen_t *screen = NULL;
    xcb_connection_t *c = tr_x11_connect(&screen);
    if (!c) {
        return -1;
    }
    const xcb_query_extension_reply_t *ext = xcb_get_extension_data(c, &xcb_xfixes_id);
    xcb_xfixes_query_version_reply_t *v =
        ext && ext->present ? xcb_xfixes_query_version_reply(c, xcb_xfixes_query_version(c, 5, 0), NULL) : NULL;
    if (!v) {
        xcb_disconnect(c);
        return -2;
    }
    free(v);
    xcb_window_t win = xcb_generate_id(c);
    xcb_create_window(c, XCB_COPY_FROM_PARENT, win, screen->root, -10, -10, 1, 1, 0,
                      XCB_WINDOW_CLASS_INPUT_ONLY, XCB_COPY_FROM_PARENT, 0, NULL);
    xcb_xfixes_select_selection_input(c, win, tr_x11_atom(c, "CLIPBOARD"),
                                      XCB_XFIXES_SELECTION_EVENT_MASK_SET_SELECTION_OWNER |
                                          XCB_XFIXES_SELECTION_EVENT_MASK_SELECTION_WINDOW_DESTROY |
                                          XCB_XFIXES_SELECTION_EVENT_MASK_SELECTION_CLIENT_CLOSE);
    xcb_flush(c);

    int rc = -1;
    while (!xcb_connection_has_error(c)) {
        xcb_generic_event_t *ev;
        bool any = false, owned = false;
        while ((ev = xcb_poll_for_event(c)) != NULL) {
            if ((ev->response_type & 0x7Fu) == ext->first_event + XCB_XFIXES_SELECTION_NOTIFY) {
                const xcb_xfixes_selection_notify_event_t *sn = (const xcb_xfixes_selection_notify_event_t *)ev;
                bool now_owned = sn->subtype == XCB_XFIXES_SELECTION_EVENT_SET_SELECTION_OWNER &&
                                 sn->owner != XCB_NONE;
                if (any && owned != now_owned) {
                    changed(userdata, !owned);
                }
                any = true;
                owned = now_owned;
            }
            free(ev);
        }
        if (any) {
            changed(userdata, !owned);
            continue;
        }
        struct pollfd p[2] = {
            {.fd = xcb_get_file_descriptor(c), .events = POLLIN},
            {.fd = stop_fd, .events = POLLIN},
        };
        (void)poll(p, 2, -1);
        if (p[1].revents) {
            rc = 0;
            break;
        }
    }
    xcb_disconnect(c);
    return rc;
}
