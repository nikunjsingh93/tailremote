/* End-to-end checks of the X11 backend against a throwaway X server (xvfb-run). */
#include "tr_input.h"
#include "tr_x11.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <xcb/xcb.h>

static int g_fail;
#define CHECK(cond)                                                      \
    do {                                                                 \
        if (!(cond)) {                                                   \
            fprintf(stderr, "FAIL %s:%d: %s\n", __func__, __LINE__, #cond); \
            g_fail++;                                                    \
        }                                                                \
    } while (0)

static xcb_connection_t *c;
static xcb_screen_t *scr;
static xcb_window_t win;

static void ms(int n) { usleep((useconds_t)n * 1000u); }
static void flush_sync(void) {
    free(xcb_get_input_focus_reply(c, xcb_get_input_focus(c), NULL));
}

typedef struct {
    pthread_mutex_t mu;
    int frames, settles;
    uint32_t w, h, pixel, corner;
    int px, py;
    int slow_ms;
} sink_t;

static void on_frame(const tr_frame_t *f, void *ud) {
    sink_t *s = (sink_t *)ud;
    pthread_mutex_lock(&s->mu);
    if (f->is_settle) s->settles++;
    else s->frames++;
    s->w = f->width;
    s->h = f->height;
    memcpy(&s->pixel, f->shm_data + (size_t)s->py * f->stride + (size_t)s->px * 4u, 4);
    memcpy(&s->corner, f->shm_data + f->shm_size - 4, 4);
    int slow = s->slow_ms;
    pthread_mutex_unlock(&s->mu);
    if (slow) ms(slow);
}

static uint32_t pixel_of(sink_t *s) {
    pthread_mutex_lock(&s->mu);
    uint32_t p = s->pixel & 0xFFFFFFu;
    pthread_mutex_unlock(&s->mu);
    return p;
}

static void fill(uint32_t rgb) {
    xcb_change_window_attributes(c, win, XCB_CW_BACK_PIXEL, &rgb);
    xcb_clear_area(c, 0, win, 0, 0, 0, 0);
    flush_sync();
}

static void test_displays(void) {
    CHECK(tr_x11_active());
    tr_display_t d[4];
    int n = tr_x11_list_displays(d, 4);
    CHECK(n >= 1);
    CHECK(d[0].width == scr->width_in_pixels && d[0].height == scr->height_in_pixels);
    CHECK(d[0].primary && d[0].id[0]);
    tr_x11_wake();
}

static void test_capture(void) {
    sink_t s = {.mu = PTHREAD_MUTEX_INITIALIZER, .px = 150, .py = 150};
    fill(0x112233);
    tr_x11_capture_t *cap = tr_x11_capture_create("does-not-exist", 60, false, on_frame, &s);
    CHECK(cap != NULL);
    ms(300);
    CHECK(s.w == scr->width_in_pixels && s.h == scr->height_in_pixels);
    CHECK(pixel_of(&s) == 0x112233);
    fill(0xAABBCC);
    ms(150);
    CHECK(pixel_of(&s) == 0xAABBCC);

    /* A still screen must not keep producing new frames. */
    ms(800);
    int before = s.frames;
    ms(500);
    CHECK(s.frames == before);
    int settles = s.settles;
    CHECK(settles > 0);
    tr_x11_capture_request_settle(cap);
    ms(300);
    CHECK(s.settles > settles);

    /* Constant change at 60 fps, then throttled to 10. */
    before = s.frames;
    for (int i = 0; i < 200; ++i) {
        fill((uint32_t)i * 1000u);
        ms(5);
    }
    int fast = s.frames - before;
    tr_x11_capture_set_fps(cap, 10);
    ms(200);
    before = s.frames;
    for (int i = 0; i < 200; ++i) {
        fill((uint32_t)i * 999u);
        ms(5);
    }
    int slow = s.frames - before;
    printf("frames in ~1 s: %d at 60 fps, %d at 10 fps\n", fast, slow);
    CHECK(fast >= 45 && fast <= 75);
    CHECK(slow >= 8 && slow <= 14);

    /* A slow encoder must still end on the newest picture. */
    s.slow_ms = 70;
    tr_x11_capture_set_fps(cap, 60);
    for (int i = 0; i < 40; ++i) {
        fill((uint32_t)i);
        ms(8);
    }
    fill(0x00FF7F);
    ms(500);
    CHECK(pixel_of(&s) == 0x00FF7F);
    s.slow_ms = 0;
    tr_x11_capture_destroy(cap);

    /* Fast open/close cycles, as when viewers reconnect. */
    for (int i = 0; i < 20; ++i) {
        cap = tr_x11_capture_create(NULL, 60, i & 1, on_frame, &s);
        ms(i);
        tr_x11_capture_destroy(cap);
    }
}

static void test_cursor(void) {
    sink_t s = {.mu = PTHREAD_MUTEX_INITIALIZER, .px = 200, .py = 200};
    uint32_t black = 0, white = 0xFFFFFF;
    xcb_pixmap_t pm = xcb_generate_id(c);
    xcb_create_pixmap(c, 1, pm, win, 16, 16);
    xcb_gcontext_t gc = xcb_generate_id(c);
    uint32_t one = 1;
    xcb_create_gc(c, gc, pm, XCB_GC_FOREGROUND, &one);
    xcb_rectangle_t r = {0, 0, 16, 16};
    xcb_poly_fill_rectangle(c, pm, gc, 1, &r);
    xcb_cursor_t cur = xcb_generate_id(c);
    xcb_create_cursor(c, cur, pm, pm, 0xFFFF, 0, 0, 0, 0, 0, 8, 8);
    xcb_change_window_attributes(c, win, XCB_CW_CURSOR, &cur);
    fill(black);
    (void)white;
    tr_x11_input_t *in = tr_x11_input_create(NULL);
    tr_x11_capture_t *cap = tr_x11_capture_create(NULL, 60, false, on_frame, &s);
    tr_x11_input_move(in, 200.0 / (scr->width_in_pixels - 1), 200.0 / (scr->height_in_pixels - 1));
    ms(200);
    CHECK(pixel_of(&s) == 0x000000);
    tr_x11_capture_set_show_cursor(cap, true);
    ms(200);
    CHECK(pixel_of(&s) == 0xFF0000);
    tr_x11_input_move(in, 0.3, 0.6);
    ms(200);
    CHECK(pixel_of(&s) == 0x000000);
    tr_x11_capture_destroy(cap);
    tr_x11_input_destroy(in);
}

typedef struct {
    uint8_t type, detail;
    uint16_t state;
} evt_t;

static int events(evt_t *out, int cap) {
    ms(60);
    flush_sync();
    int n = 0;
    xcb_generic_event_t *ev;
    while ((ev = xcb_poll_for_event(c)) != NULL) {
        uint8_t t = ev->response_type & 0x7F;
        if (t >= XCB_KEY_PRESS && t <= XCB_BUTTON_RELEASE && n < cap) {
            const xcb_key_press_event_t *k = (const xcb_key_press_event_t *)ev;
            out[n++] = (evt_t){t, k->detail, k->state};
        }
        free(ev);
    }
    return n;
}

static uint32_t typed_sym(const evt_t *e) {
    xcb_get_keyboard_mapping_reply_t *r =
        xcb_get_keyboard_mapping_reply(c, xcb_get_keyboard_mapping(c, e->detail, 1), NULL);
    uint32_t s = 0;
    if (r) {
        s = xcb_get_keyboard_mapping_keysyms(r)[(e->state & XCB_MOD_MASK_SHIFT) ? 1 : 0];
        free(r);
    }
    return s;
}

static void test_input(void) {
    evt_t e[256];
    tr_x11_input_t *in = tr_x11_input_create(NULL);
    CHECK(in != NULL);
    tr_x11_input_move(in, 0.0, 0.0);
    tr_x11_input_move(in, 1.0, 1.0);
    ms(30);
    xcb_query_pointer_reply_t *q = xcb_query_pointer_reply(c, xcb_query_pointer(c, scr->root), NULL);
    CHECK(q && q->root_x == scr->width_in_pixels - 1 && q->root_y == scr->height_in_pixels - 1);
    free(q);
    tr_x11_input_move(in, 0.2, 0.3);
    (void)events(e, 256);

    tr_x11_input_button(in, 2, true);
    tr_x11_input_button(in, 2, true);
    tr_x11_input_button(in, 2, false);
    int n = events(e, 256);
    CHECK(n == 2 && e[0].type == XCB_BUTTON_PRESS && e[0].detail == 3);

    tr_x11_input_wheel(in, 0, 100);
    n = events(e, 256);
    CHECK(n == 2 && e[0].detail == 5);
    tr_x11_input_wheel(in, 0, -240);
    n = events(e, 256);
    CHECK(n == 4 && e[0].detail == 4);
    for (int i = 0; i < 10; ++i) tr_x11_input_wheel(in, 0, 7);
    n = events(e, 256);
    CHECK(n == 2 && e[0].detail == 5);

    /* Relative motion: exact, keeps fractions, and buttons do not move the pointer. */
    tr_x11_input_move(in, 0.5, 0.5);
    ms(30);
    q = xcb_query_pointer_reply(c, xcb_query_pointer(c, scr->root), NULL);
    int px = q ? q->root_x : 0, py = q ? q->root_y : 0;
    free(q);
    tr_x11_input_move_rel(in, 37, -21);
    for (int i = 0; i < 8; ++i) tr_x11_input_move_rel(in, 0.25, 0.5);
    tr_x11_input_button(in, 0, true);
    tr_x11_input_button(in, 0, false);
    n = events(e, 256);
    CHECK(n == 2 && e[0].detail == 1);
    q = xcb_query_pointer_reply(c, xcb_query_pointer(c, scr->root), NULL);
    CHECK(q && q->root_x == px + 39 && q->root_y == py - 17);
    free(q);

    /* Ctrl reported only as a hint: pressed around the key and released again. */
    tr_x11_input_key(in, 46, true, TR_MOD_CTRL);
    tr_x11_input_key(in, 46, true, TR_MOD_CTRL);
    tr_x11_input_key(in, 46, false, TR_MOD_CTRL);
    n = events(e, 256);
    CHECK(n == 4 && e[0].detail == 37 && e[1].detail == 54 &&
          (e[1].state & XCB_MOD_MASK_CONTROL) && e[3].type == XCB_KEY_RELEASE);

    /* Real modifier keys. */
    tr_x11_input_key(in, 42, true, TR_MOD_SHIFT);
    tr_x11_input_key(in, 30, true, TR_MOD_SHIFT);
    n = events(e, 256);
    CHECK(n == 2 && e[1].detail == 38 && (e[1].state & XCB_MOD_MASK_SHIFT));
    tr_x11_input_release_all(in);
    n = events(e, 256);
    CHECK(n == 2);
    q = xcb_query_pointer_reply(c, xcb_query_pointer(c, scr->root), NULL);
    CHECK(q && (q->mask & 0xFFFF) == 0);
    free(q);

    /* Pinch zoom = Ctrl + wheel, Ctrl released at the end. */
    tr_x11_input_magnify(in, true, 0.0);
    tr_x11_input_magnify(in, true, 1.0);
    tr_x11_input_magnify(in, false, 0.0);
    n = events(e, 256);
    CHECK(n == 4 && e[1].detail == 4 && (e[1].state & XCB_MOD_MASK_CONTROL));

    tr_x11_input_text(in, "aZ1!\n");
    n = events(e, 256);
    uint32_t got[16];
    int g = 0;
    for (int i = 0; i < n; ++i) {
        if (e[i].type == XCB_KEY_PRESS && e[i].detail != 50 && g < 16) got[g++] = typed_sym(&e[i]);
    }
    CHECK(g == 5 && got[0] == 'a' && got[1] == 'Z' && got[2] == '1' && got[3] == '!' &&
          got[4] == 0xFF0D);

    /* Characters the US layout does not have. */
    tr_x11_input_text(in, "\xC3\xA9\xE0\xA4\xA8\xF0\x9F\x98\x80");
    n = events(e, 256);
    g = 0;
    for (int i = 0; i < n; ++i) {
        if (e[i].type == XCB_KEY_PRESS && g < 16) got[g++] = typed_sym(&e[i]);
    }
    CHECK(g == 3 && got[0] == 0xE9 && got[1] == 0x01000928 && got[2] == 0x0101F600);
    tr_x11_input_destroy(in);
}

static void roundtrip(const char *mime, const char *want, size_t len) {
    uint8_t *data = (uint8_t *)malloc(len);
    for (size_t i = 0; i < len; ++i) data[i] = (uint8_t)('a' + (i * 7 + i / 251) % 26);
    CHECK(tr_x11_clipboard_write(mime, data, len, NULL, 0) == 0);
    char got_mime[128];
    snprintf(got_mime, sizeof(got_mime), "%s", want);
    uint8_t *out = NULL;
    size_t out_len = 0;
    CHECK(tr_x11_clipboard_read(got_mime, sizeof(got_mime), &out, &out_len) == 0);
    CHECK(out_len == len && out && memcmp(out, data, len) == 0);
    free(out);
    free(data);
}

static void test_clipboard(void) {
    char mime[128] = "";
    uint8_t *out = NULL;
    size_t len = 0;
    CHECK(tr_x11_clipboard_read(mime, sizeof(mime), &out, &len) != 0); /* nobody owns it yet */
    roundtrip("text/plain;charset=utf-8", "", 1);
    roundtrip("text/plain;charset=utf-8", "", 65536);
    roundtrip("text/plain;charset=utf-8", "", 65537);
    roundtrip("image/png", "image/png", 5 * 1024 * 1024);

    const char *uris = "file:///tmp/a%20b\r\nfile:///tmp/c\r\n";
    CHECK(tr_x11_clipboard_write("text/uri-list", (const uint8_t *)uris, strlen(uris), NULL, 0) == 0);
    snprintf(mime, sizeof(mime), "x-special/gnome-copied-files");
    CHECK(tr_x11_clipboard_read(mime, sizeof(mime), &out, &len) == 0);
    CHECK(out && strcmp((char *)out, "copy\nfile:///tmp/a%20b\nfile:///tmp/c") == 0);
    free(out);

    CHECK(tr_x11_clipboard_write("text/html", (const uint8_t *)"<b>x</b>", 8, "x", 1) == 0);
    mime[0] = '\0';
    CHECK(tr_x11_clipboard_read(mime, sizeof(mime), &out, &len) == 0);
    CHECK(len == 1 && out && out[0] == 'x' && strcmp(mime, "text/plain;charset=utf-8") == 0);
    free(out);

    /* Interop with an independent implementation. */
    if (system("command -v xclip >/dev/null") == 0) {
        CHECK(system("printf 'from xclip' | xclip -selection clipboard") == 0);
        ms(100);
        mime[0] = '\0';
        CHECK(tr_x11_clipboard_read(mime, sizeof(mime), &out, &len) == 0);
        CHECK(out && strcmp((char *)out, "from xclip") == 0);
        free(out);
        CHECK(tr_x11_clipboard_write(NULL, (const uint8_t *)"to xclip", 8, NULL, 0) == 0);
        CHECK(system("test \"$(xclip -o -selection clipboard)\" = 'to xclip'") == 0);
    } else {
        printf("xclip not installed: interop check skipped\n");
    }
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
    atomic_store(&w->rc, tr_x11_clipboard_watch(w->stop[0], on_watch, w));
    return NULL;
}

static void test_clipboard_watch(void) {
    watch_t w;
    memset(&w, 0, sizeof(w));
    atomic_store(&w.rc, 99);
    CHECK(pipe(w.stop) == 0);
    pthread_t th;
    CHECK(pthread_create(&th, NULL, watch_main, &w) == 0);
    ms(200);
    CHECK(atomic_load(&w.copies) == 0); /* what was there before is no news */
    CHECK(tr_x11_clipboard_write(NULL, (const uint8_t *)"one", 3, NULL, 0) == 0);
    ms(200);
    CHECK(atomic_load(&w.copies) == 1);

    /* Another app copies, then closes. */
    xcb_connection_t *o = xcb_connect(NULL, NULL);
    xcb_window_t win = xcb_generate_id(o);
    xcb_create_window(o, XCB_COPY_FROM_PARENT, win, scr->root, 0, 0, 1, 1, 0, XCB_WINDOW_CLASS_INPUT_ONLY,
                      XCB_COPY_FROM_PARENT, 0, NULL);
    xcb_intern_atom_reply_t *a = xcb_intern_atom_reply(o, xcb_intern_atom(o, 0, 9, "CLIPBOARD"), NULL);
    xcb_set_selection_owner(o, win, XCB_ATOM_PRIMARY, XCB_CURRENT_TIME); /* only marked text */
    xcb_flush(o);
    ms(200);
    CHECK(atomic_load(&w.copies) == 1);
    xcb_set_selection_owner(o, win, a->atom, XCB_CURRENT_TIME);
    xcb_flush(o);
    ms(200);
    CHECK(atomic_load(&w.copies) == 2 && atomic_load(&w.emptied) == 0);
    free(a);
    xcb_disconnect(o);
    ms(200);
    CHECK(atomic_load(&w.copies) == 2 && atomic_load(&w.emptied) == 1);

    CHECK(write(w.stop[1], "x", 1) == 1);
    pthread_join(th, NULL);
    CHECK(atomic_load(&w.rc) == 0);
    close(w.stop[0]);
    close(w.stop[1]);
}

static void test_modes(void) {
    tr_outmode_info_t l;
    memset(&l, 0, sizeof(l));
    tr_outmode_add(&l, 1280, 720, 50000, 60000);
    tr_outmode_add(&l, 1920, 1080, 60000, 60000);
    tr_outmode_add(&l, 1280, 720, 59940, 60000);
    tr_outmode_add(&l, 320, 200, 60000, 60000);
    tr_outmode_sort(&l);
    CHECK(l.count == 2 && l.modes[0].width == 1920 && l.modes[1].mhz == 59940);

    tr_display_t d[4];
    CHECK(tr_x11_list_displays(d, 4) >= 1);
    tr_outmode_info_t info;
    CHECK(!tr_x11_outmode_info("no-such-monitor", 0, &info));
    CHECK(tr_x11_outmode_info(d[0].id, 0, &info));
    CHECK(info.cur.width == scr->width_in_pixels && info.cur.height == scr->height_in_pixels);
    CHECK(info.count >= 1 && !info.rescaled);
    tr_outmode_t bogus = {.width = 1234, .height = 700, .mhz = 60000};
    CHECK(!tr_x11_outmode_apply(d[0].id, &bogus, &bogus));
    CHECK(tr_x11_outmode_apply(d[0].id, &info.cur, &info.cur));
    CHECK(tr_x11_list_displays(d, 4) >= 1 && d[0].width == scr->width_in_pixels);
}

int main(void) {
    c = xcb_connect(NULL, NULL);
    if (xcb_connection_has_error(c)) {
        fprintf(stderr, "no X server\n");
        return 1;
    }
    scr = xcb_setup_roots_iterator(xcb_get_setup(c)).data;
    win = xcb_generate_id(c);
    const uint32_t vals[] = {0, 1,
                             XCB_EVENT_MASK_KEY_PRESS | XCB_EVENT_MASK_KEY_RELEASE |
                             XCB_EVENT_MASK_BUTTON_PRESS | XCB_EVENT_MASK_BUTTON_RELEASE};
    xcb_create_window(c, XCB_COPY_FROM_PARENT, win, scr->root, 0, 0, scr->width_in_pixels,
                      scr->height_in_pixels, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT, scr->root_visual,
                      XCB_CW_BACK_PIXEL | XCB_CW_OVERRIDE_REDIRECT | XCB_CW_EVENT_MASK, vals);
    xcb_map_window(c, win);
    flush_sync();
    ms(100);
    xcb_set_input_focus(c, XCB_INPUT_FOCUS_PARENT, win, XCB_CURRENT_TIME);
    flush_sync();

    test_displays();
    test_capture();
    test_cursor();
    test_input();
    test_clipboard();
    test_clipboard_watch();
    test_modes();
    printf(g_fail ? "%d check(s) FAILED\n" : "all X11 checks passed (%d failures)\n", g_fail);
    return g_fail ? 1 : 0;
}
