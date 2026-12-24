#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Virtual Xbox 360 controllers for one viewer, created through /dev/uinput. */

enum {
    TR_GAMEPAD_SLOTS = 4,
};

enum {
    TR_PAD_A = 1 << 0,
    TR_PAD_B = 1 << 1,
    TR_PAD_X = 1 << 2,
    TR_PAD_Y = 1 << 3,
    TR_PAD_LB = 1 << 4,
    TR_PAD_RB = 1 << 5,
    TR_PAD_BACK = 1 << 6,
    TR_PAD_START = 1 << 7,
    TR_PAD_L3 = 1 << 8,
    TR_PAD_R3 = 1 << 9,
    TR_PAD_UP = 1 << 10,
    TR_PAD_DOWN = 1 << 11,
    TR_PAD_LEFT = 1 << 12,
    TR_PAD_RIGHT = 1 << 13,
    TR_PAD_GUIDE = 1 << 14,
};

/* The whole controller at one moment. Axes grow to the right and downwards. */
typedef struct {
    bool connected;
    uint16_t seq;
    uint16_t buttons;
    uint8_t lt, rt;
    int16_t lx, ly, rx, ry;
} tr_gamepad_state_t;

typedef struct tr_gamepads tr_gamepads_t;

/* duration_ms is 0 with both motors off, and 65535 for "until told otherwise". */
typedef void (*tr_gamepad_rumble_fn)(void *userdata, int slot, uint8_t strong, uint8_t weak,
                                     uint16_t duration_ms);

/* Whether this user may create controllers right now. */
bool tr_gamepad_available(void);

tr_gamepads_t *tr_gamepads_create(tr_gamepad_rumble_fn on_rumble, void *userdata);
/* Never blocks. States older than the last one are ignored. */
void tr_gamepads_state(tr_gamepads_t *g, int slot, const tr_gamepad_state_t *state);
/* Let go of everything, but keep the controllers plugged in. */
void tr_gamepads_release_all(tr_gamepads_t *g);
/* Unplug them. No rumble callback runs after this returns, and later states are ignored. */
void tr_gamepads_close(tr_gamepads_t *g);
void tr_gamepads_free(tr_gamepads_t *g);
