/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Bindings: device trigger -> engine action (B-007, D-011, D-039).
 *
 * Defaults are compiled in (the arcanum-claw layout, docs/settings-inventory.md)
 * so the engine runs with no config file. A tiny text config may override any
 * entry; the parser uses only libc (no new deps, D-033).
 *
 * The map is pure data the translators read; it holds no device/SDL types and no
 * float (pad tuning is integer, feeding the deterministic virtual cursor). */
#ifndef ARCPORT_INPUT_BINDINGS_H
#define ARCPORT_INPUT_BINDINGS_H
#include "input/action.h"
#include "input/event.h"

/* A bound target: an action type plus (for HOTKEY/MENU) a command code. */
typedef struct {
    uint8_t  type; /* arc_action_type; ARC_ACT_NONE = unbound */
    uint16_t code; /* arc_cmd for HOTKEY/MENU; for key scroll: 1=up 2=down 3=left 4=right */
} arc_bind;

/* Integer tuning for the gamepad virtual cursor + camera scroll. All units are
 * integer so the cursor path is deterministic (D-025/D-026). */
typedef struct {
    int32_t deadzone;      /* stick magnitude below this is ignored (axis units) */
    int32_t cursor_speed;  /* subpixels/ms at full tilt, before acceleration (>>8 = px) */
    int32_t accel_step;    /* ramp added per update while held (ramp is x256) */
    int32_t accel_max;     /* ramp cap (x256); 256 = 1.0 (no accel), 512 = up to 2x */
    int32_t scroll_deadzone;
    int32_t scroll_div;    /* larger = slower camera scroll step accrual */
} arc_pad_tuning;

typedef struct {
    arc_bind     key[ARC_KEY_COUNT];
    arc_bind     mouse[ARC_MOUSE_BTN_COUNT];
    arc_bind     pad[ARC_PAD_BTN_COUNT];     /* base layer */
    arc_bind     pad_mod[ARC_PAD_BTN_COUNT]; /* while the modifier button is held */
    uint8_t      mod_button;                 /* arc_pad_btn used as hold-modifier (RB) */
    arc_pad_tuning tune;
} arc_bindings;

/* Fill with the compiled-in arcanum-claw defaults. */
void arc_bindings_defaults(arc_bindings *b);

/* Apply a text config over `b` (call after arc_bindings_defaults). Format:
 *   # comment
 *   <scope>.<trigger> = <value>
 * scopes: pad, pad_mod, key, mouse, tune; plus `pad.modifier = <pad button>`.
 * value for action scopes: <type> or <type>:<cmd>
 *   types: none primary secondary pause menu hotkey scroll
 *   primary/secondary are valid for pad/mouse only (a key has no cursor);
 *   scroll is valid for keys only, value: up|down|left|right
 * value for tune: an integer in the field's valid range (deadzones 0..32767).
 * Returns 0 on success; -1 on the first malformed line, writing a message into
 * err (if non-NULL, errcap bytes). Does not allocate. */
int arc_bindings_parse(arc_bindings *b, const char *text, char *err, int errcap);

#endif /* ARCPORT_INPUT_BINDINGS_H */
