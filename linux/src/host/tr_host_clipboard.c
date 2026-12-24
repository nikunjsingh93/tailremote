/* Tells the viewers when something is copied on this computer. */
#include "tr_host_internal.h"
#include "tr_input.h"

#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <unistd.h>

enum {
    CLIP_INLINE_MAX = 8192, /* longer text is announced, and the page fetches it */
    CLIP_OWN_MS     = 400,  /* the change that a viewer's own paste causes */
    CLIP_REPEAT_MS  = 2000,
};

void tr_host_clipboard_send(tr_host_t *host, const char *text, size_t len) {
    uint8_t msg[6 + CLIP_INLINE_MAX] = {0};
    size_t n = 6;
    if (!text || len == 0) {
        msg[0] = 0x15u; /* something that is not sent, such as a picture: pasting must not replace it */
        n = 1;
    } else {
        msg[0] = 0x12u;
        msg[1] = len > CLIP_INLINE_MAX;
        for (int i = 0; i < 4; ++i) msg[2 + i] = (uint8_t)(len >> (8 * i));
        if (len <= CLIP_INLINE_MAX) {
            memcpy(msg + 6, text, len);
            n += len;
        }
    }
    pthread_mutex_lock(&host->mu);
    for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
        tr_session_t *s = host->sessions[i];
        if (s && s->rtc && atomic_load(&s->connected)) tailrtc_send_datachannel_binary(s->rtc, msg, n);
    }
    pthread_mutex_unlock(&host->mu);
}

void tr_host_clipboard_own_write(tr_host_t *host) {
    atomic_store(&host->clip_own_until_ms, tr_host_now_ms() + CLIP_OWN_MS);
}

static bool anyone_there(tr_host_t *host) {
    bool any = false;
    pthread_mutex_lock(&host->mu);
    for (int i = 0; i < TR_MAX_SESSIONS; ++i) {
        any = any || (host->sessions[i] && atomic_load(&host->sessions[i]->connected));
    }
    pthread_mutex_unlock(&host->mu);
    return any;
}

typedef struct {
    tr_host_t *host;
    char *last;
    size_t last_len;
    uint64_t last_ms, emptied_ms;
} watch_t;

static void on_changed(void *userdata, int emptied) {
    watch_t *w = (watch_t *)userdata;
    uint64_t now = tr_host_now_ms();
    if (emptied) {
        w->emptied_ms = now;
        return;
    }
    if (now < atomic_load(&w->host->clip_own_until_ms) || !anyone_there(w->host)) return;

    char mime[128] = "";
    uint8_t *data = NULL;
    size_t len = 0;
    bool text = tr_clipboard_read(mime, sizeof(mime), &data, &len) == 0 && strncmp(mime, "text/plain", 10) == 0;
    if (!text) {
        tr_host_clipboard_send(w->host, NULL, 0);
    } else if (len > 0) {
        /* Some apps copy twice, and clipboard managers copy again once the app that copied has closed. */
        bool same = w->last && w->last_len == len && memcmp(w->last, data, len) == 0;
        bool again = now - w->last_ms < CLIP_REPEAT_MS || (w->emptied_ms && now - w->emptied_ms < CLIP_REPEAT_MS);
        if (!same || !again) tr_host_clipboard_send(w->host, (const char *)data, len);
        free(w->last);
        w->last = (char *)data;
        w->last_len = len;
        w->last_ms = now;
        data = NULL;
    }
    free(data);
}

static void *watch_main(void *arg) {
    watch_t w = {.host = (tr_host_t *)arg};
    struct pollfd stop = {.fd = w.host->clip_stop_fd, .events = POLLIN};
    /* The desktop may restart: look again in a while. */
    while (tr_clipboard_watch(stop.fd, on_changed, &w) == -1 && poll(&stop, 1, 5000) == 0) {
    }
    free(w.last);
    return NULL;
}

/* Runs from the first viewer on. */
void tr_host_clipboard_start_locked(tr_host_t *host) {
    if (host->clip_started) return;
    host->clip_stop_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (host->clip_stop_fd < 0) return;
    if (pthread_create(&host->clip_thread, NULL, watch_main, host) == 0) {
        host->clip_started = true;
    } else {
        close(host->clip_stop_fd);
    }
}

void tr_host_clipboard_stop(tr_host_t *host) {
    pthread_mutex_lock(&host->sleep_inhibit_mu);
    bool started = host->clip_started;
    host->clip_started = false;
    pthread_mutex_unlock(&host->sleep_inhibit_mu);
    if (!started) return;
    uint64_t one = 1;
    ssize_t ign = write(host->clip_stop_fd, &one, sizeof(one));
    (void)ign;
    pthread_join(host->clip_thread, NULL);
    close(host->clip_stop_fd);
}
