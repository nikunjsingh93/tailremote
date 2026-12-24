/* The Wayland clipboard. Needs a compositor of its own with ext-data-control-v1, for example:
 *   dbus-run-session kwin_wayland --virtual --no-lockscreen --exit-with-session ./test_datacontrol */
#include "tr_clipboard_datacontrol.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int g_fail;
#define CHECK(c) do { if (!(c)) { printf("line %d: %s\n", __LINE__, #c); g_fail++; } } while (0)

static void ms(int n) {
    struct timespec t = {n / 1000, (long)(n % 1000) * 1000000L};
    nanosleep(&t, NULL);
}

static void roundtrip(const char *mime, const char *want, size_t len) {
    uint8_t *data = (uint8_t *)malloc(len);
    for (size_t i = 0; i < len; ++i) data[i] = (uint8_t)('a' + (i * 7 + i / 251) % 26);
    CHECK(tr_dc_write(mime, data, len, NULL, 0) == 0);
    char got[128];
    snprintf(got, sizeof(got), "%s", want);
    uint8_t *out = NULL;
    size_t n = 0;
    CHECK(tr_dc_read(got, sizeof(got), &out, &n) == 0);
    CHECK(out && n == len && memcmp(out, data, len) == 0);
    free(out);
    free(data);
}

typedef struct {
    int stop[2];
    atomic_int copies, emptied, rc;
} watch_t;
static void on_watch(void *u, int emptied) {
    watch_t *w = (watch_t *)u;
    atomic_fetch_add(emptied ? &w->emptied : &w->copies, 1);
}
static void *watch_main(void *u) {
    watch_t *w = (watch_t *)u;
    atomic_store(&w->rc, tr_dc_watch(w->stop[0], on_watch, w));
    return NULL;
}

int main(void) {
    uint8_t *out = NULL;
    size_t n = 0;
    char mime[128] = "";
    if (tr_dc_read(mime, sizeof(mime), &out, &n) == TR_DC_UNSUPPORTED) {
        printf("no ext-data-control-v1 here\n");
        return 77;
    }
    free(out);
    roundtrip("text/plain;charset=utf-8", "", 1);
    roundtrip("text/plain;charset=utf-8", "", 200000);
    roundtrip("image/png", "image/png", 5 * 1024 * 1024);

    CHECK(tr_dc_write("text/html", (const uint8_t *)"<b>x</b>", 8, "x", 1) == 0);
    mime[0] = '\0';
    out = NULL;
    CHECK(tr_dc_read(mime, sizeof(mime), &out, &n) == 0);
    CHECK(out && n == 1 && out[0] == 'x' && strcmp(mime, "text/plain;charset=utf-8") == 0);
    free(out);

    watch_t w;
    memset(&w, 0, sizeof(w));
    atomic_store(&w.rc, 99);
    CHECK(pipe(w.stop) == 0);
    pthread_t th;
    CHECK(pthread_create(&th, NULL, watch_main, &w) == 0);
    ms(300);
    CHECK(atomic_load(&w.copies) == 0); /* what was there before is no news */
    CHECK(tr_dc_write(NULL, (const uint8_t *)"one", 3, NULL, 0) == 0);
    ms(300);
    CHECK(atomic_load(&w.copies) == 1);
    CHECK(tr_dc_write(NULL, (const uint8_t *)"two", 3, NULL, 0) == 0);
    ms(300);
    CHECK(atomic_load(&w.copies) == 2);
    CHECK(write(w.stop[1], "x", 1) == 1);
    pthread_join(th, NULL);
    CHECK(atomic_load(&w.rc) == 0);

    printf(g_fail ? "%d check(s) FAILED\n" : "all clipboard checks passed (%d failures)\n", g_fail);
    return g_fail ? 1 : 0;
}
