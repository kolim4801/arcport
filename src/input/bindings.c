/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "input/bindings.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>

/* ---- compiled-in defaults: the arcanum-claw layout ------------------------ */
/* Source: docs/settings-inventory.md "Input" table (antimicrox arcanum-claw).
 * Base layer and the "Holding RB" modifier layer. */

static void set_pad(arc_bindings *b, arc_pad_btn k, uint8_t type, uint16_t code)
{
    b->pad[k].type = type;
    b->pad[k].code = code;
}
static void set_mod(arc_bindings *b, arc_pad_btn k, uint8_t type, uint16_t code)
{
    b->pad_mod[k].type = type;
    b->pad_mod[k].code = code;
}
static void set_key(arc_bindings *b, arc_key k, uint8_t type, uint16_t code)
{
    b->key[k].type = type;
    b->key[k].code = code;
}

void arc_bindings_defaults(arc_bindings *b)
{
    memset(b, 0, sizeof(*b));

    b->mod_button = ARC_PAD_RB;
    b->tune.deadzone = 8000;
    b->tune.cursor_speed = 256;   /* subpixels/ms at full tilt (>>8 = 1 px/ms) */
    b->tune.accel_step = 8;       /* ramp grows while held */
    b->tune.accel_max = 512;      /* up to 2.0x */
    b->tune.scroll_deadzone = 8000;
    b->tune.scroll_div = 4096;

    /* Pad base layer. */
    set_pad(b, ARC_PAD_A, ARC_ACT_PRIMARY_DOWN, 0);   /* left click (hold = drag) */
    set_pad(b, ARC_PAD_RT, ARC_ACT_PRIMARY_DOWN, 0);  /* same as A */
    set_pad(b, ARC_PAD_LT, ARC_ACT_SECONDARY_DOWN, 0);/* right click */
    set_pad(b, ARC_PAD_B, ARC_ACT_HOTKEY, ARC_CMD_ESC);
    set_pad(b, ARC_PAD_X, ARC_ACT_MENU, ARC_CMD_INVENTORY);
    set_pad(b, ARC_PAD_Y, ARC_ACT_MENU, ARC_CMD_MAP);
    set_pad(b, ARC_PAD_START, ARC_ACT_HOTKEY, ARC_CMD_TOGGLE_TB);
    set_pad(b, ARC_PAD_BACK, ARC_ACT_MENU, ARC_CMD_OPTIONS);
    set_pad(b, ARC_PAD_LB, ARC_ACT_HOTKEY, ARC_CMD_STAND_ATTACK); /* Shift */
    set_pad(b, ARC_PAD_L3, ARC_ACT_HOTKEY, ARC_CMD_END_TURN);
    set_pad(b, ARC_PAD_R3, ARC_ACT_HOTKEY, ARC_CMD_READY_WEAPON);
    set_pad(b, ARC_PAD_DPAD_UP, ARC_ACT_HOTKEY, ARC_CMD_QUICKSLOT_1);
    set_pad(b, ARC_PAD_DPAD_DOWN, ARC_ACT_HOTKEY, ARC_CMD_QUICKSLOT_2);
    set_pad(b, ARC_PAD_DPAD_LEFT, ARC_ACT_HOTKEY, ARC_CMD_QUICKSLOT_3);
    set_pad(b, ARC_PAD_DPAD_RIGHT, ARC_ACT_HOTKEY, ARC_CMD_QUICKSLOT_4);
    /* RB is the modifier (see mod_button); GUIDE is the host launcher: unbound. */

    /* Pad modifier (RB held) layer. */
    set_mod(b, ARC_PAD_X, ARC_ACT_HOTKEY, ARC_CMD_QUICKSAVE);      /* F7 */
    set_mod(b, ARC_PAD_Y, ARC_ACT_HOTKEY, ARC_CMD_QUICKLOAD);      /* F9 */
    set_mod(b, ARC_PAD_START, ARC_ACT_HOTKEY, ARC_CMD_OSK);        /* touch keyboard */
    set_mod(b, ARC_PAD_BACK, ARC_ACT_HOTKEY, ARC_CMD_FOLLOWERS_CLOSER);
    set_mod(b, ARC_PAD_LB, ARC_ACT_HOTKEY, ARC_CMD_RUN_TOGGLE);    /* Ctrl run-click */
    set_mod(b, ARC_PAD_L3, ARC_ACT_HOTKEY, ARC_CMD_FOLLOWERS_ATTACK);
    set_mod(b, ARC_PAD_R3, ARC_ACT_HOTKEY, ARC_CMD_CENTER_PLAYER);
    set_mod(b, ARC_PAD_DPAD_UP, ARC_ACT_MENU, ARC_CMD_CHARACTER);
    set_mod(b, ARC_PAD_DPAD_DOWN, ARC_ACT_MENU, ARC_CMD_JOURNAL);
    set_mod(b, ARC_PAD_DPAD_LEFT, ARC_ACT_MENU, ARC_CMD_REST);
    set_mod(b, ARC_PAD_DPAD_RIGHT, ARC_ACT_MENU, ARC_CMD_CRAFTING);

    /* Mouse. */
    b->mouse[ARC_MOUSE_LEFT].type = ARC_ACT_PRIMARY_DOWN;
    b->mouse[ARC_MOUSE_RIGHT].type = ARC_ACT_SECONDARY_DOWN;

    /* Keyboard. Arrows and WASD scroll the camera (code = direction 1..4). */
    set_key(b, ARC_KEY_UP, ARC_ACT_SCROLL, 1);
    set_key(b, ARC_KEY_DOWN, ARC_ACT_SCROLL, 2);
    set_key(b, ARC_KEY_LEFT, ARC_ACT_SCROLL, 3);
    set_key(b, ARC_KEY_RIGHT, ARC_ACT_SCROLL, 4);
    set_key(b, ARC_KEY_W, ARC_ACT_SCROLL, 1);
    set_key(b, ARC_KEY_S, ARC_ACT_SCROLL, 2);
    set_key(b, ARC_KEY_A, ARC_ACT_SCROLL, 3);
    set_key(b, ARC_KEY_D, ARC_ACT_SCROLL, 4);
    set_key(b, ARC_KEY_ESC, ARC_ACT_HOTKEY, ARC_CMD_ESC);
    set_key(b, ARC_KEY_SPACE, ARC_ACT_PAUSE, 0);
    set_key(b, ARC_KEY_F7, ARC_ACT_HOTKEY, ARC_CMD_QUICKSAVE);
    set_key(b, ARC_KEY_F9, ARC_ACT_HOTKEY, ARC_CMD_QUICKLOAD);
    set_key(b, ARC_KEY_1, ARC_ACT_HOTKEY, ARC_CMD_QUICKSLOT_1);
    set_key(b, ARC_KEY_2, ARC_ACT_HOTKEY, ARC_CMD_QUICKSLOT_2);
    set_key(b, ARC_KEY_3, ARC_ACT_HOTKEY, ARC_CMD_QUICKSLOT_3);
    set_key(b, ARC_KEY_4, ARC_ACT_HOTKEY, ARC_CMD_QUICKSLOT_4);
    set_key(b, ARC_KEY_I, ARC_ACT_MENU, ARC_CMD_INVENTORY);
    set_key(b, ARC_KEY_C, ARC_ACT_MENU, ARC_CMD_CHARACTER);
    set_key(b, ARC_KEY_M, ARC_ACT_MENU, ARC_CMD_MAP);
    set_key(b, ARC_KEY_J, ARC_ACT_MENU, ARC_CMD_JOURNAL);
    set_key(b, ARC_KEY_L, ARC_ACT_MENU, ARC_CMD_LOGBOOK);
    set_key(b, ARC_KEY_O, ARC_ACT_MENU, ARC_CMD_OPTIONS);
    set_key(b, ARC_KEY_R, ARC_ACT_HOTKEY, ARC_CMD_REGROUP);
    set_key(b, ARC_KEY_G, ARC_ACT_HOTKEY, ARC_CMD_REGROUP);
}

/* ---- text config parser --------------------------------------------------- */

typedef struct { const char *name; int value; } arc_name_val;

static const arc_name_val k_scope[] = {
    {"pad", 0}, {"pad_mod", 1}, {"key", 2}, {"mouse", 3}, {"tune", 4}, {NULL, 0}
};
static const arc_name_val k_type[] = {
    {"none", ARC_ACT_NONE}, {"primary", ARC_ACT_PRIMARY_DOWN},
    {"secondary", ARC_ACT_SECONDARY_DOWN}, {"pause", ARC_ACT_PAUSE},
    {"menu", ARC_ACT_MENU}, {"hotkey", ARC_ACT_HOTKEY}, {"scroll", ARC_ACT_SCROLL},
    {NULL, 0}
};
static const arc_name_val k_pad[] = {
    {"a", ARC_PAD_A}, {"b", ARC_PAD_B}, {"x", ARC_PAD_X}, {"y", ARC_PAD_Y},
    {"lb", ARC_PAD_LB}, {"rb", ARC_PAD_RB}, {"back", ARC_PAD_BACK},
    {"start", ARC_PAD_START}, {"guide", ARC_PAD_GUIDE}, {"l3", ARC_PAD_L3},
    {"r3", ARC_PAD_R3}, {"dpad_up", ARC_PAD_DPAD_UP}, {"dpad_down", ARC_PAD_DPAD_DOWN},
    {"dpad_left", ARC_PAD_DPAD_LEFT}, {"dpad_right", ARC_PAD_DPAD_RIGHT},
    {"lt", ARC_PAD_LT}, {"rt", ARC_PAD_RT}, {NULL, 0}
};
static const arc_name_val k_key[] = {
    {"up", ARC_KEY_UP}, {"down", ARC_KEY_DOWN}, {"left", ARC_KEY_LEFT},
    {"right", ARC_KEY_RIGHT}, {"esc", ARC_KEY_ESC}, {"space", ARC_KEY_SPACE},
    {"enter", ARC_KEY_ENTER}, {"tab", ARC_KEY_TAB}, {"lshift", ARC_KEY_LSHIFT},
    {"lctrl", ARC_KEY_LCTRL}, {"f7", ARC_KEY_F7}, {"f9", ARC_KEY_F9},
    {"1", ARC_KEY_1}, {"2", ARC_KEY_2}, {"3", ARC_KEY_3}, {"4", ARC_KEY_4},
    {"5", ARC_KEY_5}, {"6", ARC_KEY_6}, {"7", ARC_KEY_7}, {"8", ARC_KEY_8},
    {"i", ARC_KEY_I}, {"c", ARC_KEY_C}, {"m", ARC_KEY_M}, {"j", ARC_KEY_J},
    {"l", ARC_KEY_L}, {"o", ARC_KEY_O}, {"r", ARC_KEY_R}, {"e", ARC_KEY_E},
    {"b", ARC_KEY_B}, {"g", ARC_KEY_G},
    {"w", ARC_KEY_W}, {"a", ARC_KEY_A}, {"s", ARC_KEY_S}, {"d", ARC_KEY_D},
    {"t", ARC_KEY_T}, {"9", ARC_KEY_9}, {"0", ARC_KEY_0},
    {"f10", ARC_KEY_F10},
    {"f11", ARC_KEY_F11},
    {NULL, 0}
};
static const arc_name_val k_mouse[] = {
    {"left", ARC_MOUSE_LEFT}, {"right", ARC_MOUSE_RIGHT}, {"middle", ARC_MOUSE_MIDDLE},
    {NULL, 0}
};
static const arc_name_val k_cmd[] = {
    {"inventory", ARC_CMD_INVENTORY}, {"character", ARC_CMD_CHARACTER},
    {"map", ARC_CMD_MAP}, {"journal", ARC_CMD_JOURNAL}, {"logbook", ARC_CMD_LOGBOOK},
    {"options", ARC_CMD_OPTIONS}, {"rest", ARC_CMD_REST}, {"crafting", ARC_CMD_CRAFTING},
    {"esc", ARC_CMD_ESC}, {"quicksave", ARC_CMD_QUICKSAVE}, {"quickload", ARC_CMD_QUICKLOAD},
    {"toggle_tb", ARC_CMD_TOGGLE_TB}, {"end_turn", ARC_CMD_END_TURN},
    {"ready_weapon", ARC_CMD_READY_WEAPON}, {"center_player", ARC_CMD_CENTER_PLAYER},
    {"followers_closer", ARC_CMD_FOLLOWERS_CLOSER}, {"followers_attack", ARC_CMD_FOLLOWERS_ATTACK},
    {"regroup", ARC_CMD_REGROUP}, {"run_toggle", ARC_CMD_RUN_TOGGLE},
    {"stand_attack", ARC_CMD_STAND_ATTACK}, {"osk", ARC_CMD_OSK},
    {"quickslot_1", ARC_CMD_QUICKSLOT_1}, {"quickslot_2", ARC_CMD_QUICKSLOT_2},
    {"quickslot_3", ARC_CMD_QUICKSLOT_3}, {"quickslot_4", ARC_CMD_QUICKSLOT_4},
    {NULL, 0}
};
static const arc_name_val k_dir[] = {
    {"up", 1}, {"down", 2}, {"left", 3}, {"right", 4}, {NULL, 0}
};
static const arc_name_val k_tune[] = {
    {"deadzone", 0}, {"cursor_speed", 1}, {"accel_step", 2}, {"accel_max", 3},
    {"scroll_deadzone", 4}, {"scroll_div", 5}, {NULL, 0}
};

static int lookup(const arc_name_val *t, const char *s, int *out)
{
    for (; t->name; t++) {
        if (strcmp(t->name, s) == 0) { *out = t->value; return 0; }
    }
    return -1;
}

/* Copy s[a..b) into dst (dst_cap incl NUL), trimming ASCII spaces/tabs. */
static void trim_copy(char *dst, int cap, const char *s, int a, int b)
{
    while (a < b && (s[a] == ' ' || s[a] == '\t')) a++;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' ||
                     s[b - 1] == '\r')) b--;
    int n = b - a;
    if (n > cap - 1) n = cap - 1;
    if (n < 0) n = 0;
    memcpy(dst, s + a, (size_t)n);
    dst[n] = '\0';
}

static int fail(char *err, int errcap, int line, const char *msg, const char *tok)
{
    if (err && errcap > 0)
        snprintf(err, (size_t)errcap, "line %d: %s '%s'", line, msg, tok ? tok : "");
    return -1;
}

/* Parse "<type>" or "<type>:<code>" into a bind, given the scope. */
static int parse_target(int scope, const char *val, arc_bind *out,
                        char *err, int errcap, int line)
{
    char type_s[24], code_s[24];
    const char *colon = strchr(val, ':');
    if (colon) {
        trim_copy(type_s, sizeof type_s, val, 0, (int)(colon - val));
        trim_copy(code_s, sizeof code_s, colon + 1, 0, (int)strlen(colon + 1));
    } else {
        trim_copy(type_s, sizeof type_s, val, 0, (int)strlen(val));
        code_s[0] = '\0';
    }

    int type;
    if (lookup(k_type, type_s, &type) != 0)
        return fail(err, errcap, line, "unknown action type", type_s);

    /* primary/secondary clicks need a cursor position; only the pad (virtual
     * cursor) and mouse translators provide one. The keyboard translator has no
     * coordinate source, so a key bound to primary/secondary would be a silent
     * no-op -- reject it at parse time instead (codex review). */
    if (scope == 2 /* key */ &&
        (type == ARC_ACT_PRIMARY_DOWN || type == ARC_ACT_SECONDARY_DOWN))
        return fail(err, errcap, line, "primary/secondary not valid for keys", type_s);

    int code = 0;
    if (type == ARC_ACT_MENU || type == ARC_ACT_HOTKEY) {
        if (!code_s[0] || lookup(k_cmd, code_s, &code) != 0)
            return fail(err, errcap, line, "menu/hotkey needs a command", code_s);
    } else if (type == ARC_ACT_SCROLL) {
        if (scope != 2 /* key */ )
            return fail(err, errcap, line, "scroll binding only valid for keys", val);
        if (!code_s[0] || lookup(k_dir, code_s, &code) != 0)
            return fail(err, errcap, line, "scroll needs a direction", code_s);
    } else if (code_s[0]) {
        return fail(err, errcap, line, "action takes no command", code_s);
    }

    out->type = (uint8_t)type;
    out->code = (uint16_t)code;
    return 0;
}

int arc_bindings_parse(arc_bindings *b, const char *text, char *err, int errcap)
{
    int line = 0;
    const char *p = text;
    while (*p) {
        const char *eol = p;
        while (*eol && *eol != '\n') eol++;
        line++;

        /* skip leading space; ignore blanks and comments */
        const char *s = p;
        while (s < eol && (*s == ' ' || *s == '\t')) s++;
        if (s >= eol || *s == '#') { p = (*eol) ? eol + 1 : eol; continue; }

        const char *eq = s;
        while (eq < eol && *eq != '=') eq++;
        if (eq >= eol)
            return fail(err, errcap, line, "missing '='", "");

        const char *dot = s;
        while (dot < eq && *dot != '.') dot++;
        if (dot >= eq)
            return fail(err, errcap, line, "missing '.' in left side", "");

        char scope_s[16], trig_s[24], val_s[48];
        trim_copy(scope_s, sizeof scope_s, s, 0, (int)(dot - s));
        trim_copy(trig_s, sizeof trig_s, dot + 1, 0, (int)(eq - dot - 1));
        trim_copy(val_s, sizeof val_s, eq + 1, 0, (int)(eol - eq - 1));

        int scope;
        if (lookup(k_scope, scope_s, &scope) != 0)
            return fail(err, errcap, line, "unknown scope", scope_s);

        if (scope == 4) { /* tune */
            int field;
            if (lookup(k_tune, trig_s, &field) != 0)
                return fail(err, errcap, line, "unknown tune field", trig_s);
            char *end = NULL;
            errno = 0;
            long v = strtol(val_s, &end, 10);
            if (end == val_s || *end != '\0')
                return fail(err, errcap, line, "tune value not an integer", val_s);
            /* Per-field safe bounds. Unchecked values let later integer math
             * overflow (UB): a negative deadzone makes a resting stick read as
             * deflected, and a huge accel_step overflows the ramp accumulator
             * (codex review / CodeRabbit). deadzones are axis magnitudes
             * (0..32767); the rest are positive scales kept well inside int32.
             * accel_max must stay >= the 256 ramp floor; scroll_div must be
             * non-zero (it divides the scroll accumulator). */
            static const long k_lo[] = { 0, 0, 0, 256, 0, 1 };
            static const long k_hi[] = { 32767, 1000000, 1000000,
                                         1000000, 32767, 1000000 };
            if (errno == ERANGE || v < k_lo[field] || v > k_hi[field])
                return fail(err, errcap, line, "tune value out of range", val_s);
            int32_t *fp[] = { &b->tune.deadzone, &b->tune.cursor_speed,
                              &b->tune.accel_step, &b->tune.accel_max,
                              &b->tune.scroll_deadzone, &b->tune.scroll_div };
            *fp[field] = (int32_t)v;
            p = (*eol) ? eol + 1 : eol;
            continue;
        }

        if (scope == 0 /* pad */ && strcmp(trig_s, "modifier") == 0) {
            int btn;
            if (lookup(k_pad, val_s, &btn) != 0)
                return fail(err, errcap, line, "unknown pad button", val_s);
            b->mod_button = (uint8_t)btn;
            p = (*eol) ? eol + 1 : eol;
            continue;
        }

        arc_bind tgt;
        if (parse_target(scope, val_s, &tgt, err, errcap, line) != 0)
            return -1;

        int idx;
        switch (scope) {
        case 0: /* pad */
            if (lookup(k_pad, trig_s, &idx) != 0)
                return fail(err, errcap, line, "unknown pad button", trig_s);
            b->pad[idx] = tgt; break;
        case 1: /* pad_mod */
            if (lookup(k_pad, trig_s, &idx) != 0)
                return fail(err, errcap, line, "unknown pad button", trig_s);
            b->pad_mod[idx] = tgt; break;
        case 2: /* key */
            if (lookup(k_key, trig_s, &idx) != 0)
                return fail(err, errcap, line, "unknown key", trig_s);
            b->key[idx] = tgt; break;
        case 3: /* mouse */
            if (lookup(k_mouse, trig_s, &idx) != 0)
                return fail(err, errcap, line, "unknown mouse button", trig_s);
            b->mouse[idx] = tgt; break;
        default: break;
        }
        p = (*eol) ? eol + 1 : eol;
    }
    return 0;
}
