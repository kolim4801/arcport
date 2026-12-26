/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Abstract device events (B-007, D-039).
 *
 * The device-independent event stream the translators consume. A platform layer
 * (src/platform/input_sdl.c) decodes SDL_Event into these; tests synthesise them
 * directly. Keeping this struct free of any SDL/OS type is what lets src/input/
 * compile and be unit-tested with no windowing system (CLAUDE.md: SDL out of
 * src/input).
 *
 * Positions are already in render space (960x600 / 800x600 integer pixels): the
 * platform layer maps window/touch coordinates into render space before emitting,
 * so translators stay pure and resolution-agnostic. Timestamps `t_ms` come from
 * the fixed integer ms clock (B-008 / core/clock.h), never the display refresh —
 * gesture timing (touch) is measured against them. */
#ifndef ARCPORT_INPUT_EVENT_H
#define ARCPORT_INPUT_EVENT_H
#include <stdint.h>

typedef enum {
    ARC_EV_NONE = 0,
    ARC_EV_MOUSE_MOTION, /* x,y = render-space position */
    ARC_EV_MOUSE_BUTTON, /* code = arc_mouse_btn, value = 1 down / 0 up */
    ARC_EV_MOUSE_WHEEL,  /* x,y = signed wheel delta (steps) */
    ARC_EV_KEY,          /* code = arc_key, value = 1 down / 0 up */
    ARC_EV_PAD_BUTTON,   /* code = arc_pad_btn, value = 1/0, device = pad slot */
    ARC_EV_PAD_AXIS,     /* code = arc_pad_axis, value = -32768..32767, device = pad slot */
    ARC_EV_TOUCH         /* code = arc_touch_phase, value = finger id, x,y = render-space */
} arc_ev_type;

/* Mouse buttons. */
typedef enum {
    ARC_MOUSE_LEFT = 0,
    ARC_MOUSE_RIGHT,
    ARC_MOUSE_MIDDLE,
    ARC_MOUSE_BTN_COUNT
} arc_mouse_btn;

/* Gamepad buttons. Triggers are surfaced as buttons (the platform layer
 * thresholds the trigger axis) so the claw map "A / RT = left click,
 * LT = right click" is expressible as a plain button binding. */
typedef enum {
    ARC_PAD_A = 0,
    ARC_PAD_B,
    ARC_PAD_X,
    ARC_PAD_Y,
    ARC_PAD_LB,
    ARC_PAD_RB,
    ARC_PAD_BACK,
    ARC_PAD_START,
    ARC_PAD_GUIDE,
    ARC_PAD_L3,
    ARC_PAD_R3,
    ARC_PAD_DPAD_UP,
    ARC_PAD_DPAD_DOWN,
    ARC_PAD_DPAD_LEFT,
    ARC_PAD_DPAD_RIGHT,
    ARC_PAD_LT,
    ARC_PAD_RT,
    ARC_PAD_BTN_COUNT
} arc_pad_btn;

/* Gamepad analog axes (sticks only; triggers are buttons above). */
typedef enum {
    ARC_PAD_AXIS_LX = 0,
    ARC_PAD_AXIS_LY,
    ARC_PAD_AXIS_RX,
    ARC_PAD_AXIS_RY,
    ARC_PAD_AXIS_COUNT
} arc_pad_axis;

/* Touch phases (value field carries the finger id). */
typedef enum {
    ARC_TOUCH_DOWN = 0,
    ARC_TOUCH_MOVE,
    ARC_TOUCH_UP
} arc_touch_phase;

/* Compact keyboard set: only the keys the game binds. The platform layer maps
 * SDL scancodes into these; everything else is dropped. Keep ARC_KEY_NONE at 0
 * so a zeroed event is inert. */
typedef enum {
    ARC_KEY_NONE = 0,
    ARC_KEY_UP,
    ARC_KEY_DOWN,
    ARC_KEY_LEFT,
    ARC_KEY_RIGHT,
    ARC_KEY_ESC,
    ARC_KEY_SPACE,
    ARC_KEY_ENTER,
    ARC_KEY_TAB,
    ARC_KEY_LSHIFT,
    ARC_KEY_LCTRL,
    ARC_KEY_F7,
    ARC_KEY_F9,
    ARC_KEY_1,
    ARC_KEY_2,
    ARC_KEY_3,
    ARC_KEY_4,
    ARC_KEY_5,
    ARC_KEY_6,
    ARC_KEY_7,
    ARC_KEY_8,
    ARC_KEY_I,
    ARC_KEY_C,
    ARC_KEY_M,
    ARC_KEY_J,
    ARC_KEY_L,
    ARC_KEY_O,
    ARC_KEY_R,
    ARC_KEY_E,
    ARC_KEY_B,
    ARC_KEY_G,
    ARC_KEY_W,
    ARC_KEY_A,
    ARC_KEY_S,
    ARC_KEY_D,
    ARC_KEY_F10,
    ARC_KEY_F11,
    ARC_KEY_T,
    ARC_KEY_9,
    ARC_KEY_0,
    ARC_KEY_RCTRL,
    ARC_KEY_RSHIFT,
    ARC_KEY_COUNT
} arc_key;

typedef struct {
    uint8_t  type;   /* arc_ev_type */
    uint8_t  device; /* pad slot (0/1); 0 for mouse/kbd/touch */
    uint16_t code;   /* button / key / axis / touch-phase */
    int32_t  value;  /* pressed flag, axis value, wheel delta, or finger id */
    int32_t  x, y;   /* render-space position (motion/wheel/touch) */
    uint32_t t_ms;   /* fixed-clock timestamp (ms) */
} arc_input_event;

#endif /* ARCPORT_INPUT_EVENT_H */
