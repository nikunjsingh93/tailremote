#include "tr_clipboard_datacontrol.h"

#include "ext-data-control-v1-client-protocol.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

enum {
    DC_MAX_BYTES  = 16 * 1024 * 1024,
    DC_TIMEOUT_MS = 1500,
    DC_SEND_MS    = 5000,
    DC_MAX_TYPES  = 32,
};

typedef struct {
    struct wl_display *dpy;
    struct wl_registry *reg;
    struct wl_seat *seat;
    struct ext_data_control_manager_v1 *mgr;
    struct ext_data_control_device_v1 *dev;
    /* reading */
    struct ext_data_control_offer_v1 *offer;
    char *types[DC_MAX_TYPES];
    int ntypes;
    /* watching */
    unsigned changes;
    bool emptied;
    bool finished;
    /* writing */
    struct ext_data_control_source_v1 *src;
    const char *mimes[8];
    int nmimes;
    uint8_t *data, *alt;
    size_t len, alt_len;
    bool cancelled;
} dc_t;

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ---- connection ---- */

static void on_global(void *u, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t version) {
    dc_t *dc = (dc_t *)u;
    (void)version;
    if (!dc->seat && strcmp(iface, "wl_seat") == 0) {
        dc->seat = (struct wl_seat *)wl_registry_bind(reg, name, &wl_seat_interface, 1);
    } else if (!dc->mgr && strcmp(iface, "ext_data_control_manager_v1") == 0) {
        dc->mgr = (struct ext_data_control_manager_v1 *)wl_registry_bind(
            reg, name, &ext_data_control_manager_v1_interface, 1);
    }
}
static void on_global_remove(void *u, struct wl_registry *reg, uint32_t name) { (void)u; (void)reg; (void)name; }
static const struct wl_registry_listener k_registry = {on_global, on_global_remove};

static void forget_offer(dc_t *dc) {
    for (int i = 0; i < dc->ntypes; ++i) free(dc->types[i]);
    dc->ntypes = 0;
    if (dc->offer) ext_data_control_offer_v1_destroy(dc->offer);
    dc->offer = NULL;
}

/* An offer's types arrive between data_offer and selection, so they go to a list of its own first. */
typedef struct {
    char *types[DC_MAX_TYPES];
    int n;
} types_t;

static void on_offer_type(void *u, struct ext_data_control_offer_v1 *offer, const char *mime) {
    (void)offer;
    types_t *t = (types_t *)u;
    if (t && t->n < DC_MAX_TYPES && (t->types[t->n] = strdup(mime)) != NULL) t->n++;
}
static const struct ext_data_control_offer_v1_listener k_offer = {on_offer_type};

static void on_data_offer(void *u, struct ext_data_control_device_v1 *dev, struct ext_data_control_offer_v1 *offer) {
    (void)u; (void)dev;
    ext_data_control_offer_v1_add_listener(offer, &k_offer, calloc(1, sizeof(types_t)));
}

static types_t *drop_types(struct ext_data_control_offer_v1 *offer) {
    types_t *t = (types_t *)ext_data_control_offer_v1_get_user_data(offer);
    ext_data_control_offer_v1_set_user_data(offer, NULL);
    return t;
}

static void on_selection(void *u, struct ext_data_control_device_v1 *dev, struct ext_data_control_offer_v1 *offer) {
    dc_t *dc = (dc_t *)u;
    (void)dev;
    forget_offer(dc);
    dc->changes++;
    if (!offer) {
        dc->emptied = true;
        return;
    }
    types_t *t = drop_types(offer);
    if (t) {
        memcpy(dc->types, t->types, sizeof(t->types));
        dc->ntypes = t->n;
        free(t);
    }
    dc->offer = offer;
}

static void on_finished(void *u, struct ext_data_control_device_v1 *dev) {
    (void)dev;
    ((dc_t *)u)->finished = true;
}

/* Text that is only marked, for the middle mouse button: not a copy. */
static void on_primary(void *u, struct ext_data_control_device_v1 *dev, struct ext_data_control_offer_v1 *offer) {
    (void)u; (void)dev;
    if (!offer) return;
    types_t *t = drop_types(offer);
    for (int i = 0; t && i < t->n; ++i) free(t->types[i]);
    free(t);
    ext_data_control_offer_v1_destroy(offer);
}

static const struct ext_data_control_device_v1_listener k_device = {
    .data_offer = on_data_offer,
    .selection = on_selection,
    .finished = on_finished,
    .primary_selection = on_primary,
};

static void dc_close(dc_t *dc) {
    if (!dc->dpy) return;
    forget_offer(dc);
    if (dc->src) ext_data_control_source_v1_destroy(dc->src);
    if (dc->dev) ext_data_control_device_v1_destroy(dc->dev);
    if (dc->mgr) ext_data_control_manager_v1_destroy(dc->mgr);
    if (dc->seat) wl_seat_destroy(dc->seat);
    if (dc->reg) wl_registry_destroy(dc->reg);
    wl_display_flush(dc->dpy);
    wl_display_disconnect(dc->dpy);
    dc->dpy = NULL;
}

/* Connects and learns the current selection. */
static int dc_open(dc_t *dc) {
    memset(dc, 0, sizeof(*dc));
    dc->dpy = wl_display_connect(NULL);
    if (!dc->dpy) return -1;
    dc->reg = wl_display_get_registry(dc->dpy);
    wl_registry_add_listener(dc->reg, &k_registry, dc);
    if (wl_display_roundtrip(dc->dpy) < 0) {
        dc_close(dc);
        return -1;
    }
    if (!dc->mgr || !dc->seat) {
        dc_close(dc);
        return TR_DC_UNSUPPORTED;
    }
    dc->dev = ext_data_control_manager_v1_get_data_device(dc->mgr, dc->seat);
    ext_data_control_device_v1_add_listener(dc->dev, &k_device, dc);
    if (wl_display_roundtrip(dc->dpy) < 0) {
        dc_close(dc);
        return -1;
    }
    return 0;
}

/* Handles events until something arrives on stop_fd (returns 1), the connection ends (-1) or time is up (0). */
static int dc_wait(dc_t *dc, int stop_fd, int timeout_ms) {
    while (wl_display_prepare_read(dc->dpy) != 0) {
        if (wl_display_dispatch_pending(dc->dpy) < 0) return -1;
    }
    (void)wl_display_flush(dc->dpy);
    struct pollfd p[2] = {
        {.fd = wl_display_get_fd(dc->dpy), .events = POLLIN},
        {.fd = stop_fd, .events = POLLIN},
    };
    int r = poll(p, 2, timeout_ms);
    if (r <= 0 || !(p[0].revents & POLLIN)) {
        wl_display_cancel_read(dc->dpy);
        if (r < 0 && errno != EINTR) return -1;
        if (r > 0 && (p[0].revents & (POLLERR | POLLHUP))) return -1;
    } else if (wl_display_read_events(dc->dpy) < 0) {
        return -1;
    }
    if (wl_display_dispatch_pending(dc->dpy) < 0) return -1;
    return r > 0 && p[1].revents ? 1 : 0;
}

/* ---- reading ---- */

static bool has_type(const dc_t *dc, const char *mime) {
    for (int i = 0; i < dc->ntypes; ++i) {
        if (strcmp(dc->types[i], mime) == 0) return true;
    }
    return false;
}

static int receive(dc_t *dc, const char *mime, uint8_t **out, size_t *out_len) {
    int fd[2];
    if (pipe2(fd, O_CLOEXEC) != 0) return -1;
    ext_data_control_offer_v1_receive(dc->offer, mime, fd[1]);
    (void)wl_display_flush(dc->dpy);
    close(fd[1]);
    (void)fcntl(fd[0], F_SETFL, O_NONBLOCK);

    uint8_t *buf = NULL;
    size_t len = 0, cap = 0;
    int64_t deadline = now_ms() + DC_TIMEOUT_MS;
    int rc = -1;
    for (;;) {
        if (cap - len < 4097) {
            size_t want = cap ? cap * 2 : 16384;
            uint8_t *grown = want <= 2u * DC_MAX_BYTES ? (uint8_t *)realloc(buf, want) : NULL;
            if (!grown) break;
            buf = grown;
            cap = want;
        }
        ssize_t n = read(fd[0], buf + len, cap - len - 1);
        if (n > 0) {
            len += (size_t)n;
            if (len > DC_MAX_BYTES) break;
            deadline = now_ms() + DC_TIMEOUT_MS;
            continue;
        }
        if (n == 0) {
            rc = 0;
            break;
        }
        if (errno == EINTR) continue;
        int64_t left = deadline - now_ms();
        if ((errno != EAGAIN && errno != EWOULDBLOCK) || left <= 0) break;
        struct pollfd p = {.fd = fd[0], .events = POLLIN};
        (void)poll(&p, 1, (int)left);
    }
    close(fd[0]);
    if (rc != 0) {
        free(buf);
        return -1;
    }
    buf[len] = '\0';
    *out = buf;
    *out_len = len;
    return 0;
}

int tr_dc_read(char *mime_out, size_t mime_cap, uint8_t **data_out, size_t *len_out) {
    dc_t dc;
    int rc = dc_open(&dc);
    if (rc != 0) return rc;
    rc = -1;
    if (dc.offer && !has_type(&dc, "x-kde-passwordManagerHint")) {
        const char *hint = mime_out && mime_cap > 0 && mime_out[0] ? mime_out : NULL;
        const char *order[] = {hint, "text/plain;charset=utf-8", "UTF8_STRING", "text/plain", "image/png"};
        char chosen[128] = "";
        for (size_t i = 0; i < sizeof(order) / sizeof(order[0]) && !chosen[0]; ++i) {
            if (order[i] && has_type(&dc, order[i])) snprintf(chosen, sizeof(chosen), "%s", order[i]);
        }
        if (chosen[0] && receive(&dc, chosen, data_out, len_out) == 0) {
            rc = 0;
            bool text = strcmp(chosen, "UTF8_STRING") == 0 || strcmp(chosen, "text/plain") == 0;
            if (mime_out && mime_cap > 0) {
                snprintf(mime_out, mime_cap, "%s", text ? "text/plain;charset=utf-8" : chosen);
            }
        }
    }
    dc_close(&dc);
    return rc;
}

/* ---- writing: whoever copied hands the data over on request, so a thread stays until the next copy ---- */

static void on_send(void *u, struct ext_data_control_source_v1 *src, const char *mime, int32_t fd) {
    dc_t *dc = (dc_t *)u;
    (void)src;
    bool alt = dc->alt && (strncmp(mime, "text/plain", 10) == 0 || strcmp(mime, "UTF8_STRING") == 0);
    const uint8_t *data = alt ? dc->alt : dc->data;
    size_t len = alt ? dc->alt_len : dc->len;
    (void)fcntl(fd, F_SETFL, O_NONBLOCK);
    int64_t deadline = now_ms() + DC_SEND_MS;
    for (size_t off = 0; off < len;) {
        ssize_t n = write(fd, data + off, len - off);
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        int64_t left = deadline - now_ms();
        if ((n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) || left <= 0) break;
        struct pollfd p = {.fd = fd, .events = POLLOUT};
        (void)poll(&p, 1, (int)left);
    }
    close(fd);
}
static void on_cancelled(void *u, struct ext_data_control_source_v1 *src) {
    (void)src;
    ((dc_t *)u)->cancelled = true;
}
static const struct ext_data_control_source_v1_listener k_source = {on_send, on_cancelled};

static void writer_free(dc_t *dc) {
    dc_close(dc);
    free(dc->data);
    free(dc->alt);
    free(dc);
}

static void *writer_main(void *arg) {
    dc_t *dc = (dc_t *)arg;
    sigset_t pipe_set; /* an app that stops reading halfway must not end the host */
    sigemptyset(&pipe_set);
    sigaddset(&pipe_set, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &pipe_set, NULL);
    while (!dc->cancelled && dc_wait(dc, -1, -1) >= 0) {
    }
    writer_free(dc);
    return NULL;
}

static uint8_t *copy_bytes(const void *data, size_t len) {
    uint8_t *p = (uint8_t *)malloc(len + 1);
    if (p && len) memcpy(p, data, len);
    return p;
}

int tr_dc_write(const char *mime, const uint8_t *data, size_t len, const char *alt_text, size_t alt_len) {
    if (len > DC_MAX_BYTES || alt_len > DC_MAX_BYTES) return -1;
    dc_t *dc = (dc_t *)malloc(sizeof(*dc));
    if (!dc) return -1;
    int rc = dc_open(dc);
    if (rc != 0) {
        free(dc);
        return rc;
    }
    dc->data = copy_bytes(data, len);
    if (alt_text && alt_len > 0) dc->alt = copy_bytes(alt_text, alt_len);
    dc->len = len;
    dc->alt_len = alt_len;
    if (!dc->data) {
        writer_free(dc);
        return -1;
    }

    dc->src = ext_data_control_manager_v1_create_data_source(dc->mgr);
    ext_data_control_source_v1_add_listener(dc->src, &k_source, dc);
    bool text = !mime || !mime[0] || strncmp(mime, "text/plain", 10) == 0;
    if (!text) ext_data_control_source_v1_offer(dc->src, mime);
    if (text || dc->alt || strcmp(mime, "text/uri-list") == 0) {
        static const char *const k_text[] = {"text/plain;charset=utf-8", "text/plain", "UTF8_STRING"};
        for (size_t i = 0; i < 3; ++i) ext_data_control_source_v1_offer(dc->src, k_text[i]);
    }
    ext_data_control_device_v1_set_selection(dc->dev, dc->src);
    pthread_t th;
    if (wl_display_roundtrip(dc->dpy) < 0 || pthread_create(&th, NULL, writer_main, dc) != 0) {
        writer_free(dc);
        return -1;
    }
    pthread_detach(th);
    return 0;
}

/* ---- watching ---- */

int tr_dc_watch(int stop_fd, void (*changed)(void *userdata, int emptied), void *userdata) {
    dc_t dc;
    int rc = dc_open(&dc);
    if (rc != 0) return rc;
    dc.changes = 0; /* what is there already is no news */
    dc.emptied = false;
    while ((rc = dc_wait(&dc, stop_fd, -1)) == 0 && !dc.finished) {
        if (!dc.changes) continue;
        dc.changes = 0;
        if (dc.emptied) changed(userdata, 1);
        dc.emptied = false;
        if (dc.offer) changed(userdata, 0);
    }
    dc_close(&dc);
    return rc == 1 ? 0 : -1;
}
