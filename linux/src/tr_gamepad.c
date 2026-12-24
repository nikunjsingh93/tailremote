#include "tr_gamepad.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define UINPUT_PATH "/dev/uinput"

enum {
    QUEUE_LEN = 128,
    MAX_EFFECTS = 16,
    RUMBLE_FOREVER = 65535,
    SILENCE_MS = 2000, /* the viewer repeats a held state every 500 ms */
};

typedef struct {
    bool used, playing;
    uint8_t strong, weak;
    uint16_t length_ms;
} effect_t;

typedef struct {
    int fd;
    bool failed; /* do not retry on every message */
    tr_gamepad_state_t now;
    uint64_t heard_ms;
    effect_t effects[MAX_EFFECTS];
} pad_t;

typedef struct {
    int slot;
    tr_gamepad_state_t state;
} item_t;

struct tr_gamepads {
    tr_gamepad_rumble_fn on_rumble;
    void *userdata;

    pthread_mutex_t mu; /* guards everything up to "pads" */
    bool started, closed;
    pthread_t thread;
    item_t queue[QUEUE_LEN];
    int head, count;
    tr_gamepad_state_t last[TR_GAMEPAD_SLOTS]; /* newest state accepted */
    bool has_last[TR_GAMEPAD_SLOTS];

    int wake;
    pad_t pads[TR_GAMEPAD_SLOTS]; /* worker thread only */
};

static const struct {
    uint16_t bit;
    uint16_t code;
} k_buttons[] = {
    {TR_PAD_A, BTN_A},         {TR_PAD_B, BTN_B},         {TR_PAD_X, BTN_X},
    {TR_PAD_Y, BTN_Y},         {TR_PAD_LB, BTN_TL},       {TR_PAD_RB, BTN_TR},
    {TR_PAD_BACK, BTN_SELECT}, {TR_PAD_START, BTN_START}, {TR_PAD_GUIDE, BTN_MODE},
    {TR_PAD_L3, BTN_THUMBL},   {TR_PAD_R3, BTN_THUMBR},
};
#define N_BUTTONS (sizeof(k_buttons) / sizeof(k_buttons[0]))

bool tr_gamepad_available(void) {
    return access(UINPUT_PATH, R_OK | W_OK) == 0;
}

static bool add_axis(int fd, uint16_t code, int min, int max, int fuzz, int flat) {
    struct uinput_abs_setup abs;
    memset(&abs, 0, sizeof(abs));
    abs.code = code;
    abs.absinfo.minimum = min;
    abs.absinfo.maximum = max;
    abs.absinfo.fuzz = fuzz;
    abs.absinfo.flat = flat;
    return ioctl(fd, UI_SET_ABSBIT, code) == 0 && ioctl(fd, UI_ABS_SETUP, &abs) == 0;
}

/* Looks exactly like a wired Xbox 360 controller, which every game and emulator knows. */
static int plug_in(int slot) {
    int fd = open(UINPUT_PATH, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "gamepad: cannot open %s: %s\n", UINPUT_PATH, strerror(errno));
        return -1;
    }
    bool ok = ioctl(fd, UI_SET_EVBIT, EV_KEY) == 0 && ioctl(fd, UI_SET_EVBIT, EV_ABS) == 0 &&
              ioctl(fd, UI_SET_EVBIT, EV_FF) == 0 && ioctl(fd, UI_SET_FFBIT, FF_RUMBLE) == 0;
    for (size_t i = 0; ok && i < N_BUTTONS; ++i) ok = ioctl(fd, UI_SET_KEYBIT, k_buttons[i].code) == 0;
    static const uint16_t sticks[] = {ABS_X, ABS_Y, ABS_RX, ABS_RY};
    for (size_t i = 0; ok && i < 4; ++i) ok = add_axis(fd, sticks[i], -32768, 32767, 16, 128);
    ok = ok && add_axis(fd, ABS_Z, 0, 255, 0, 0) && add_axis(fd, ABS_RZ, 0, 255, 0, 0) &&
         add_axis(fd, ABS_HAT0X, -1, 1, 0, 0) && add_axis(fd, ABS_HAT0Y, -1, 1, 0, 0);

    char phys[32];
    snprintf(phys, sizeof(phys), "tailremote/pad%d", slot);
    struct uinput_setup setup;
    memset(&setup, 0, sizeof(setup));
    setup.id.bustype = BUS_USB;
    setup.id.vendor = 0x045e;
    setup.id.product = 0x028e;
    setup.id.version = 0x0110;
    setup.ff_effects_max = MAX_EFFECTS;
    snprintf(setup.name, sizeof(setup.name), "Microsoft X-Box 360 pad");
    ok = ok && ioctl(fd, UI_SET_PHYS, phys) == 0 && ioctl(fd, UI_DEV_SETUP, &setup) == 0 &&
         ioctl(fd, UI_DEV_CREATE) == 0;
    if (!ok) {
        fprintf(stderr, "gamepad: cannot create a controller: %s\n", strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

static void unplug(pad_t *p) {
    if (p->fd >= 0) {
        (void)ioctl(p->fd, UI_DEV_DESTROY);
        close(p->fd);
    }
    memset(p, 0, sizeof(*p));
    p->fd = -1;
}

typedef struct {
    struct input_event ev[32];
    int n;
} batch_t;

static void put(batch_t *b, uint16_t type, uint16_t code, int32_t value) {
    if (b->n >= (int)(sizeof(b->ev) / sizeof(b->ev[0]))) return;
    struct input_event *e = &b->ev[b->n++];
    memset(e, 0, sizeof(*e));
    e->type = type;
    e->code = code;
    e->value = value;
}

static int hat(uint16_t buttons, uint16_t neg, uint16_t pos) {
    return ((buttons & pos) ? 1 : 0) - ((buttons & neg) ? 1 : 0);
}

static void apply(pad_t *p, const tr_gamepad_state_t *s) {
    batch_t b = {.n = 0};
    const tr_gamepad_state_t *o = &p->now;
    for (size_t i = 0; i < N_BUTTONS; ++i) {
        if ((s->buttons ^ o->buttons) & k_buttons[i].bit) {
            put(&b, EV_KEY, k_buttons[i].code, (s->buttons & k_buttons[i].bit) ? 1 : 0);
        }
    }
    const struct {
        uint16_t code;
        int was, is;
    } axes[] = {
        {ABS_X, o->lx, s->lx},
        {ABS_Y, o->ly, s->ly},
        {ABS_RX, o->rx, s->rx},
        {ABS_RY, o->ry, s->ry},
        {ABS_Z, o->lt, s->lt},
        {ABS_RZ, o->rt, s->rt},
        {ABS_HAT0X, hat(o->buttons, TR_PAD_LEFT, TR_PAD_RIGHT), hat(s->buttons, TR_PAD_LEFT, TR_PAD_RIGHT)},
        {ABS_HAT0Y, hat(o->buttons, TR_PAD_UP, TR_PAD_DOWN), hat(s->buttons, TR_PAD_UP, TR_PAD_DOWN)},
    };
    for (size_t i = 0; i < sizeof(axes) / sizeof(axes[0]); ++i) {
        if (axes[i].was != axes[i].is) put(&b, EV_ABS, axes[i].code, axes[i].is);
    }
    p->now = *s;
    if (b.n == 0) return;
    put(&b, EV_SYN, SYN_REPORT, 0);
    ssize_t want = (ssize_t)((size_t)b.n * sizeof(b.ev[0]));
    if (write(p->fd, b.ev, (size_t)want) != want) {
        fprintf(stderr, "gamepad: write failed: %s\n", strerror(errno));
    }
}

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static bool at_rest(const tr_gamepad_state_t *s) {
    return !s->buttons && !s->lt && !s->rt && !s->lx && !s->ly && !s->rx && !s->ry;
}

/* Lets go when the viewer has gone silent in the middle of a push, so nobody runs off a cliff.
 * Returns how long poll() may sleep. */
static int let_go_if_silent(tr_gamepads_t *g) {
    int timeout = -1;
    const uint64_t now = now_ms();
    for (int i = 0; i < TR_GAMEPAD_SLOTS; ++i) {
        pad_t *p = &g->pads[i];
        if (p->fd < 0 || at_rest(&p->now)) continue;
        if (now - p->heard_ms >= SILENCE_MS) {
            apply(p, &(tr_gamepad_state_t){.connected = true});
        } else {
            timeout = SILENCE_MS / 4;
        }
    }
    return timeout;
}

static void handle(tr_gamepads_t *g, const item_t *it) {
    pad_t *p = &g->pads[it->slot];
    if (!it->state.connected) {
        unplug(p);
        return;
    }
    if (p->fd < 0) {
        if (p->failed) return;
        p->fd = plug_in(it->slot);
        if (p->fd < 0) {
            p->failed = true;
            return;
        }
    }
    p->heard_ms = now_ms();
    apply(p, &it->state);
}

static void report_rumble(tr_gamepads_t *g, int slot) {
    const pad_t *p = &g->pads[slot];
    uint8_t strong = 0, weak = 0;
    uint16_t ms = 0;
    for (int i = 0; i < MAX_EFFECTS; ++i) {
        const effect_t *e = &p->effects[i];
        if (!e->used || !e->playing) continue;
        if (e->strong > strong) strong = e->strong;
        if (e->weak > weak) weak = e->weak;
        if (e->length_ms > ms) ms = e->length_ms;
    }
    if (!strong && !weak) ms = 0;
    if (g->on_rumble) g->on_rumble(g->userdata, slot, strong, weak, ms);
}

/* A game waits for the answer to an upload, so these must always be served. */
static void read_rumble(tr_gamepads_t *g, int slot) {
    pad_t *p = &g->pads[slot];
    struct input_event ev;
    bool changed = false;
    while (read(p->fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
        if (ev.type == EV_UINPUT && ev.code == UI_FF_UPLOAD) {
            struct uinput_ff_upload up;
            memset(&up, 0, sizeof(up));
            up.request_id = (uint32_t)ev.value;
            if (ioctl(p->fd, UI_BEGIN_FF_UPLOAD, &up) != 0) continue;
            const int id = up.effect.id;
            if (id >= 0 && id < MAX_EFFECTS && up.effect.type == FF_RUMBLE) {
                effect_t *e = &p->effects[id];
                e->used = true;
                e->strong = (uint8_t)(up.effect.u.rumble.strong_magnitude >> 8);
                e->weak = (uint8_t)(up.effect.u.rumble.weak_magnitude >> 8);
                e->length_ms = up.effect.replay.length ? up.effect.replay.length : RUMBLE_FOREVER;
                changed |= e->playing;
                up.retval = 0;
            } else {
                up.retval = -EINVAL;
            }
            (void)ioctl(p->fd, UI_END_FF_UPLOAD, &up);
        } else if (ev.type == EV_UINPUT && ev.code == UI_FF_ERASE) {
            struct uinput_ff_erase er;
            memset(&er, 0, sizeof(er));
            er.request_id = (uint32_t)ev.value;
            if (ioctl(p->fd, UI_BEGIN_FF_ERASE, &er) != 0) continue;
            if (er.effect_id < MAX_EFFECTS) {
                changed |= p->effects[er.effect_id].playing;
                memset(&p->effects[er.effect_id], 0, sizeof(effect_t));
            }
            er.retval = 0;
            (void)ioctl(p->fd, UI_END_FF_ERASE, &er);
        } else if (ev.type == EV_FF && ev.code < MAX_EFFECTS) {
            p->effects[ev.code].playing = ev.value > 0;
            changed = true;
        }
    }
    if (changed) report_rumble(g, slot);
}

static void *worker(void *arg) {
    tr_gamepads_t *g = (tr_gamepads_t *)arg;
    for (;;) {
        for (;;) {
            pthread_mutex_lock(&g->mu);
            const bool closed = g->closed;
            const bool any = g->count > 0;
            item_t it;
            if (any) {
                it = g->queue[g->head];
                g->head = (g->head + 1) % QUEUE_LEN;
                g->count--;
            }
            pthread_mutex_unlock(&g->mu);
            if (closed) goto done;
            if (!any) break;
            handle(g, &it);
        }
        struct pollfd fds[1 + TR_GAMEPAD_SLOTS];
        fds[0] = (struct pollfd){.fd = g->wake, .events = POLLIN};
        for (int i = 0; i < TR_GAMEPAD_SLOTS; ++i) {
            fds[1 + i] = (struct pollfd){.fd = g->pads[i].fd, .events = POLLIN}; /* -1 is skipped */
        }
        if (poll(fds, 1 + TR_GAMEPAD_SLOTS, let_go_if_silent(g)) < 0) {
            if (errno != EINTR) break;
            continue; /* fds were not filled in */
        }
        if (fds[0].revents & POLLIN) {
            uint64_t n;
            (void)!read(g->wake, &n, sizeof(n));
        }
        for (int i = 0; i < TR_GAMEPAD_SLOTS; ++i) {
            if (fds[1 + i].revents & POLLIN) read_rumble(g, i);
        }
    }
done:
    for (int i = 0; i < TR_GAMEPAD_SLOTS; ++i) unplug(&g->pads[i]);
    return NULL;
}

tr_gamepads_t *tr_gamepads_create(tr_gamepad_rumble_fn on_rumble, void *userdata) {
    tr_gamepads_t *g = (tr_gamepads_t *)calloc(1, sizeof(*g));
    if (!g) return NULL;
    g->wake = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (g->wake < 0) {
        free(g);
        return NULL;
    }
    g->on_rumble = on_rumble;
    g->userdata = userdata;
    pthread_mutex_init(&g->mu, NULL);
    for (int i = 0; i < TR_GAMEPAD_SLOTS; ++i) g->pads[i].fd = -1;
    return g;
}

static void wake(tr_gamepads_t *g) {
    const uint64_t one = 1;
    (void)!write(g->wake, &one, sizeof(one));
}

static void push_locked(tr_gamepads_t *g, int slot, const tr_gamepad_state_t *s) {
    if (g->count == QUEUE_LEN) { /* the worker is stuck: the oldest state matters least */
        g->head = (g->head + 1) % QUEUE_LEN;
        g->count--;
    }
    g->queue[(g->head + g->count) % QUEUE_LEN] = (item_t){.slot = slot, .state = *s};
    g->count++;
}

void tr_gamepads_state(tr_gamepads_t *g, int slot, const tr_gamepad_state_t *state) {
    if (!g || !state || slot < 0 || slot >= TR_GAMEPAD_SLOTS) return;
    pthread_mutex_lock(&g->mu);
    const bool stale = g->has_last[slot] && (int16_t)(uint16_t)(state->seq - g->last[slot].seq) <= 0;
    if (!g->closed && !stale) {
        if (!g->started) g->started = pthread_create(&g->thread, NULL, worker, g) == 0;
        if (g->started) {
            g->last[slot] = *state;
            g->has_last[slot] = true;
            push_locked(g, slot, state);
            wake(g);
        }
    }
    pthread_mutex_unlock(&g->mu);
}

void tr_gamepads_release_all(tr_gamepads_t *g) {
    if (!g) return;
    pthread_mutex_lock(&g->mu);
    for (int i = 0; g->started && !g->closed && i < TR_GAMEPAD_SLOTS; ++i) {
        if (!g->has_last[i] || !g->last[i].connected) continue;
        g->last[i] = (tr_gamepad_state_t){.connected = true, .seq = g->last[i].seq};
        push_locked(g, i, &g->last[i]);
        wake(g);
    }
    pthread_mutex_unlock(&g->mu);
}

void tr_gamepads_close(tr_gamepads_t *g) {
    if (!g) return;
    pthread_mutex_lock(&g->mu);
    const bool join = g->started && !g->closed;
    g->closed = true;
    wake(g);
    pthread_mutex_unlock(&g->mu);
    if (join) pthread_join(g->thread, NULL);
}

void tr_gamepads_free(tr_gamepads_t *g) {
    if (!g) return;
    tr_gamepads_close(g);
    close(g->wake);
    pthread_mutex_destroy(&g->mu);
    free(g);
}
