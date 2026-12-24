#include "tr_x11_internal.h"
#include "input/tr_input_xkb.h"
#include "tr_input.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <xcb/randr.h>
#include <xcb/xtest.h>

enum {
    /* X keycodes are evdev keycodes + 8 with the evdev/libinput rules. */
    EVDEV_OFFSET = 8,

    KEY_ENTER      = 28,
    KEY_TAB        = 15,
    KEY_LEFTCTRL   = 29,
    KEY_LEFTSHIFT  = 42,
    KEY_RIGHTSHIFT = 54,
    KEY_LEFTALT    = 56,
    KEY_RIGHTCTRL  = 97,
    KEY_RIGHTALT   = 100,
    KEY_LEFTMETA   = 125,
    KEY_RIGHTMETA  = 126,

    MAX_SPARE      = 16,
    MAX_CLICKS     = 30,
};

/* Browser pixels per wheel click: about what one click scrolls in X11 toolkits. */
#define WHEEL_PX_PER_CLICK 50.0

typedef struct {
    xcb_keycode_t code;
    uint32_t      cp; /* 0 = unused */
} spare_key_t;

struct tr_x11_input {
    xcb_connection_t *c;
    xcb_screen_t     *screen;
    uint8_t           randr_event;
    char              display_id[64];
    tr_display_t      mon;

    bool     pressed[256];    /* by X keycode */
    uint32_t buttons;         /* by DOM button index */
    double   wheel_x, wheel_y;
    double   rel_x, rel_y;    /* sub-pixel remainder of relative motion */
    bool     magnify_ctrl;

    uint8_t  synth_mods;      /* TR_MOD_* pressed only because of a hint */
    uint8_t  synth_key;       /* X keycode they belong to */

    xcb_keycode_t min_code, max_code;
    int           per_code;
    xcb_keysym_t *syms;
    spare_key_t   spare[MAX_SPARE];
    int           spare_count, spare_next;
};

static const struct {
    uint8_t mod;
    uint8_t left, right;
} k_mods[] = {
    {TR_MOD_SHIFT, KEY_LEFTSHIFT, KEY_RIGHTSHIFT},
    {TR_MOD_CTRL,  KEY_LEFTCTRL,  KEY_RIGHTCTRL},
    {TR_MOD_ALT,   KEY_LEFTALT,   KEY_RIGHTALT},
    {TR_MOD_META,  KEY_LEFTMETA,  KEY_RIGHTMETA},
};
enum { MOD_COUNT = sizeof(k_mods) / sizeof(k_mods[0]) };

static void fake(tr_x11_input_t *in, uint8_t type, uint8_t detail, int16_t x, int16_t y) {
    xcb_test_fake_input(in->c, type, detail, XCB_CURRENT_TIME, in->screen->root, x, y, 0);
}

static void fake_key(tr_x11_input_t *in, uint8_t code, bool down) {
    fake(in, down ? XCB_KEY_PRESS : XCB_KEY_RELEASE, code, 0, 0);
}

static void sync_server(tr_x11_input_t *in) {
    free(xcb_get_input_focus_reply(in->c, xcb_get_input_focus(in->c), NULL));
}

/* ---- keymap ---- */

static bool code_is_empty(const tr_x11_input_t *in, int code) {
    const xcb_keysym_t *s = in->syms + (code - in->min_code) * in->per_code;
    for (int i = 0; i < in->per_code; ++i) {
        if (s[i] != 0) {
            return false;
        }
    }
    return true;
}

static void load_keymap(tr_x11_input_t *in) {
    const xcb_setup_t *setup = xcb_get_setup(in->c);
    in->min_code = setup->min_keycode;
    in->max_code = setup->max_keycode;
    free(in->syms);
    in->syms = NULL;
    in->per_code = 0;
    int count = in->max_code - in->min_code + 1;
    xcb_get_keyboard_mapping_reply_t *r = xcb_get_keyboard_mapping_reply(
        in->c, xcb_get_keyboard_mapping(in->c, in->min_code, (uint8_t)count), NULL);
    if (r && r->keysyms_per_keycode > 0) {
        size_t n = (size_t)count * r->keysyms_per_keycode;
        in->syms = (xcb_keysym_t *)malloc(n * sizeof(*in->syms));
        if (in->syms) {
            in->per_code = r->keysyms_per_keycode;
            memcpy(in->syms, xcb_get_keyboard_mapping_keysyms(r), n * sizeof(*in->syms));
        }
    }
    free(r);
}

static void find_spares(tr_x11_input_t *in) {
    in->spare_count = 0;
    if (!in->syms) {
        return;
    }
    /* From the top: high keycodes are the least likely to exist on a real keyboard. */
    for (int code = in->max_code; code >= in->min_code && in->spare_count < MAX_SPARE; --code) {
        if (code_is_empty(in, code)) {
            in->spare[in->spare_count].code = (xcb_keycode_t)code;
            in->spare[in->spare_count].cp = 0;
            in->spare_count++;
        }
    }
}

static void clear_spares(tr_x11_input_t *in) {
    const xcb_keysym_t none[2] = {0, 0};
    bool any = false;
    for (int i = 0; i < in->spare_count; ++i) {
        if (in->spare[i].cp != 0) {
            xcb_change_keyboard_mapping(in->c, 1, in->spare[i].code, 2, none);
            in->spare[i].cp = 0;
            any = true;
        }
    }
    if (any) {
        sync_server(in);
    }
}

static xcb_keysym_t cp_to_keysym(uint32_t cp) {
    if ((cp >= 0x20 && cp <= 0x7E) || (cp >= 0xA0 && cp <= 0xFF)) {
        return cp;
    }
    return 0x01000000u | cp;
}

/* ---- pointer target ---- */

static void refresh_monitor(tr_x11_input_t *in) {
    tr_display_t m;
    if (tr_x11_pick_monitor(in->c, in->screen, in->display_id, &m)) {
        in->mon = m;
    }
}

static void pump_events(tr_x11_input_t *in) {
    bool layout = false, keymap = false;
    xcb_generic_event_t *ev;
    while ((ev = xcb_poll_for_event(in->c)) != NULL) {
        uint8_t type = ev->response_type & 0x7Fu;
        if (type == XCB_MAPPING_NOTIFY) {
            /* Our own spare-key remaps never touch the keys looked up here. */
            const xcb_mapping_notify_event_t *mn = (const xcb_mapping_notify_event_t *)ev;
            bool ours = false;
            for (int i = 0; i < in->spare_count; ++i) {
                ours = ours || (mn->count == 1 && mn->first_keycode == in->spare[i].code);
            }
            keymap = keymap || (mn->request == XCB_MAPPING_KEYBOARD && !ours);
        } else if (in->randr_event &&
                   (type == in->randr_event + XCB_RANDR_SCREEN_CHANGE_NOTIFY ||
                    type == in->randr_event + XCB_RANDR_NOTIFY)) {
            layout = true;
        }
        free(ev);
    }
    if (keymap) {
        clear_spares(in);
        load_keymap(in);
        find_spares(in);
    }
    if (layout) {
        refresh_monitor(in);
    }
}

/* ---- lifecycle ---- */

tr_x11_input_t *tr_x11_input_create(const char *display_id) {
    tr_x11_input_t *in = (tr_x11_input_t *)calloc(1, sizeof(*in));
    if (!in) {
        return NULL;
    }
    in->c = tr_x11_connect(&in->screen);
    if (!in->c) {
        free(in);
        return NULL;
    }
    const xcb_query_extension_reply_t *ext = xcb_get_extension_data(in->c, &xcb_test_id);
    if (!ext || !ext->present) {
        fprintf(stderr, "[x11] XTEST extension missing: mouse and keyboard disabled\n");
        xcb_disconnect(in->c);
        free(in);
        return NULL;
    }
    ext = xcb_get_extension_data(in->c, &xcb_randr_id);
    if (ext && ext->present) {
        in->randr_event = ext->first_event;
        xcb_randr_select_input(in->c, in->screen->root,
                               XCB_RANDR_NOTIFY_MASK_SCREEN_CHANGE |
                               XCB_RANDR_NOTIFY_MASK_CRTC_CHANGE);
    }
    load_keymap(in);
    find_spares(in);
    tr_x11_input_set_output(in, display_id);
    return in;
}

void tr_x11_input_destroy(tr_x11_input_t *in) {
    if (!in) {
        return;
    }
    tr_x11_input_release_all(in);
    clear_spares(in);
    sync_server(in);
    xcb_disconnect(in->c);
    free(in->syms);
    free(in);
}

void tr_x11_input_set_output(tr_x11_input_t *in, const char *display_id) {
    snprintf(in->display_id, sizeof(in->display_id), "%s", display_id ? display_id : "");
    refresh_monitor(in);
    xcb_flush(in->c);
}

/* ---- pointer ---- */

void tr_x11_input_move(tr_x11_input_t *in, double nx, double ny) {
    pump_events(in);
    int x = in->mon.x + (int)(nx * (in->mon.width - 1) + 0.5);
    int y = in->mon.y + (int)(ny * (in->mon.height - 1) + 0.5);
    fake(in, XCB_MOTION_NOTIFY, 0, (int16_t)x, (int16_t)y);
    xcb_flush(in->c);
}

void tr_x11_input_move_rel(tr_x11_input_t *in, double dx, double dy) {
    in->rel_x += dx;
    in->rel_y += dy;
    int x = (int)in->rel_x;
    int y = (int)in->rel_y;
    in->rel_x -= x;
    in->rel_y -= y;
    if (x != 0 || y != 0) {
        /* detail 1 = relative. Also produces the XInput2 raw events most games read. */
        fake(in, XCB_MOTION_NOTIFY, 1, (int16_t)x, (int16_t)y);
        xcb_flush(in->c);
    }
}

static uint8_t dom_button_to_x(uint32_t b) {
    static const uint8_t map[5] = {1, 2, 3, 8, 9};
    return b < 5u ? map[b] : 0;
}

void tr_x11_input_button(tr_x11_input_t *in, uint32_t dom_button, bool down) {
    uint8_t b = dom_button_to_x(dom_button);
    if (!b) {
        return;
    }
    uint32_t bit = 1u << dom_button;
    if (((in->buttons & bit) != 0) == down) {
        return;
    }
    in->buttons ^= bit;
    fake(in, down ? XCB_BUTTON_PRESS : XCB_BUTTON_RELEASE, b, 0, 0);
    xcb_flush(in->c);
}

static void wheel_axis(tr_x11_input_t *in, double *acc, double px, uint8_t neg, uint8_t pos) {
    if ((*acc > 0 && px < 0) || (*acc < 0 && px > 0)) {
        *acc = 0; /* direction change: do not work off the old remainder first */
    }
    if (fmod(px, 100.0) == 0.0 || fmod(px, 120.0) == 0.0) {
        *acc += px / (fmod(px, 100.0) == 0.0 ? 100.0 : 120.0); /* wheel notch = one click */
    } else {
        *acc += px / WHEEL_PX_PER_CLICK; /* trackpad: follow the pixels */
    }
    int clicks = (int)*acc;
    *acc -= clicks;
    uint8_t b = clicks < 0 ? neg : pos;
    if (clicks < 0) clicks = -clicks;
    if (clicks > MAX_CLICKS) clicks = MAX_CLICKS;
    while (clicks-- > 0) {
        fake(in, XCB_BUTTON_PRESS, b, 0, 0);
        fake(in, XCB_BUTTON_RELEASE, b, 0, 0);
    }
}

void tr_x11_input_wheel(tr_x11_input_t *in, double dx, double dy) {
    if (dy != 0.0) wheel_axis(in, &in->wheel_y, dy, 4, 5);
    if (dx != 0.0) wheel_axis(in, &in->wheel_x, dx, 6, 7);
    xcb_flush(in->c);
}

void tr_x11_input_magnify(tr_x11_input_t *in, bool active, double amount) {
    const uint8_t ctrl = KEY_LEFTCTRL + EVDEV_OFFSET;
    if (active && !in->magnify_ctrl && !in->pressed[ctrl]) {
        fake_key(in, ctrl, true);
        in->magnify_ctrl = true;
    }
    if (active && amount != 0.0) {
        if (amount > 4.0) amount = 4.0;
        if (amount < -4.0) amount = -4.0;
        wheel_axis(in, &in->wheel_y, -amount * 100.0, 4, 5);
    }
    if (!active && in->magnify_ctrl) {
        if (!in->pressed[ctrl]) {
            fake_key(in, ctrl, false);
        }
        in->magnify_ctrl = false;
    }
    xcb_flush(in->c);
}

/* ---- keyboard ---- */

static bool is_modifier(uint32_t evdev) {
    for (int i = 0; i < MOD_COUNT; ++i) {
        if (evdev == k_mods[i].left || evdev == k_mods[i].right) {
            return true;
        }
    }
    return false;
}

static void release_synth(tr_x11_input_t *in) {
    for (int i = 0; i < MOD_COUNT; ++i) {
        if ((in->synth_mods & k_mods[i].mod) &&
            !in->pressed[k_mods[i].left + EVDEV_OFFSET]) {
            fake_key(in, (uint8_t)(k_mods[i].left + EVDEV_OFFSET), false);
        }
    }
    in->synth_mods = 0;
    in->synth_key = 0;
}

void tr_x11_input_key(tr_x11_input_t *in, uint32_t evdev, bool down, uint8_t mods) {
    pump_events(in);
    uint32_t code32 = evdev + EVDEV_OFFSET;
    if (code32 < in->min_code || code32 > in->max_code) {
        return;
    }
    uint8_t code = (uint8_t)code32;
    if (in->pressed[code] == down) {
        return; /* the X server repeats held keys itself */
    }

    if (down && in->synth_mods) {
        release_synth(in);
    }
    if (down && !is_modifier(evdev)) {
        /* The viewer can report a modifier it never sent as a key (on-screen keyboards). */
        for (int i = 0; i < MOD_COUNT; ++i) {
            if ((mods & k_mods[i].mod) && !in->pressed[k_mods[i].left + EVDEV_OFFSET] &&
                !in->pressed[k_mods[i].right + EVDEV_OFFSET]) {
                fake_key(in, (uint8_t)(k_mods[i].left + EVDEV_OFFSET), true);
                in->synth_mods |= k_mods[i].mod;
                in->synth_key = code;
            }
        }
    }
    in->pressed[code] = down;
    fake_key(in, code, down);
    if (!down && in->synth_mods && in->synth_key == code) {
        release_synth(in);
    }
    xcb_flush(in->c);
}

/* Finds cp on the first group's plain or shifted level. */
static bool lookup_cp(const tr_x11_input_t *in, uint32_t cp, uint8_t *code_out, bool *shift_out) {
    if (!in->syms) {
        return false;
    }
    xcb_keysym_t want = cp_to_keysym(cp);
    for (int level = 0; level < 2 && level < in->per_code; ++level) {
        for (int code = in->min_code; code <= in->max_code; ++code) {
            if (in->syms[(code - in->min_code) * in->per_code + level] == want) {
                *code_out = (uint8_t)code;
                *shift_out = (level == 1);
                return true;
            }
        }
    }
    /* A key listing only "a" also gives "A" with Shift (core protocol rule). */
    if (cp >= 'A' && cp <= 'Z' && lookup_cp(in, cp + 32u, code_out, shift_out) && !*shift_out) {
        *shift_out = true;
        return true;
    }
    return false;
}

/* Maps cp onto an unused keycode so that any character can be typed. */
static uint8_t spare_for_cp(tr_x11_input_t *in, uint32_t cp) {
    if (in->spare_count == 0) {
        return 0;
    }
    for (int i = 0; i < in->spare_count; ++i) {
        if (in->spare[i].cp == cp) {
            return in->spare[i].code;
        }
    }
    spare_key_t *s = &in->spare[in->spare_next];
    in->spare_next = (in->spare_next + 1) % in->spare_count;
    xcb_keysym_t sym = cp_to_keysym(cp);
    const xcb_keysym_t syms[2] = {sym, sym};
    xcb_change_keyboard_mapping(in->c, 1, s->code, 2, syms);
    s->cp = cp;
    sync_server(in);
    /* Applications reload the keymap asynchronously; typing sooner loses the character. */
    usleep(15000);
    return s->code;
}

void tr_x11_input_text(tr_x11_input_t *in, const char *utf8) {
    pump_events(in);
    const uint8_t shift = KEY_LEFTSHIFT + EVDEV_OFFSET;

    uint16_t state = 0;
    xcb_query_pointer_reply_t *qp = xcb_query_pointer_reply(
        in->c, xcb_query_pointer(in->c, in->screen->root), NULL);
    if (qp) {
        state = qp->mask;
        free(qp);
    }
    bool other_group = ((state >> 13) & 3u) != 0;
    bool caps = (state & XCB_MOD_MASK_LOCK) != 0;

    /* Held modifiers would change what the characters mean. */
    uint8_t held[MOD_COUNT * 2];
    int held_n = 0;
    for (int i = 0; i < MOD_COUNT; ++i) {
        const uint8_t codes[2] = {(uint8_t)(k_mods[i].left + EVDEV_OFFSET),
                                  (uint8_t)(k_mods[i].right + EVDEV_OFFSET)};
        for (int k = 0; k < 2; ++k) {
            if (in->pressed[codes[k]]) {
                fake_key(in, codes[k], false);
                held[held_n++] = codes[k];
            }
        }
    }

    const char *p = utf8;
    int emitted = 0;
    while (*p && emitted < 4096) {
        uint32_t cp = 0;
        if (!tr_xkb_utf8_next(&p, &cp)) {
            continue;
        }
        if (cp == '\r' && *p == '\n') {
            p++;
        }
        uint8_t code = 0;
        bool need_shift = false;
        if (cp == '\n' || cp == '\r') {
            code = KEY_ENTER + EVDEV_OFFSET;
        } else if (cp == '\t') {
            code = KEY_TAB + EVDEV_OFFSET;
        } else if (cp < 0x20 || cp == 0x7F) {
            continue;
        } else if (!other_group && lookup_cp(in, cp, &code, &need_shift)) {
            bool letter = (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z');
            if (caps && letter) {
                need_shift = !need_shift;
            }
        } else {
            code = spare_for_cp(in, cp);
        }
        if (!code) {
            continue;
        }
        if (in->pressed[code]) {
            fake_key(in, code, false);
            in->pressed[code] = false;
        }
        if (need_shift) fake_key(in, shift, true);
        fake_key(in, code, true);
        fake_key(in, code, false);
        if (need_shift) fake_key(in, shift, false);
        emitted++;
    }

    for (int i = 0; i < held_n; ++i) {
        fake_key(in, held[i], true);
    }
    xcb_flush(in->c);
}

void tr_x11_input_release_all(tr_x11_input_t *in) {
    release_synth(in);
    tr_x11_input_magnify(in, false, 0.0);
    for (int code = 0; code < 256; ++code) {
        if (in->pressed[code]) {
            in->pressed[code] = false;
            fake_key(in, (uint8_t)code, false);
        }
    }
    for (uint32_t b = 0; b < 5u; ++b) {
        if (in->buttons & (1u << b)) {
            fake(in, XCB_BUTTON_RELEASE, dom_button_to_x(b), 0, 0);
        }
    }
    in->buttons = 0;
    in->wheel_x = in->wheel_y = 0;
    in->rel_x = in->rel_y = 0;
    xcb_flush(in->c);
}
