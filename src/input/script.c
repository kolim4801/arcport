/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "input/script.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>

void arc_input_script_init(arc_input_script *s)
{
    if (!s) return;
    s->events = NULL;
    s->count = 0;
    s->cap = 0;
    s->max_t_ms = 0;
}

void arc_input_script_free(arc_input_script *s)
{
    if (!s) return;
    free(s->events);
    s->events = NULL;
    s->count = 0;
    s->cap = 0;
    s->max_t_ms = 0;
}

static int append_event(arc_input_script *s, const arc_input_event *e)
{
    if (s->count >= s->cap) {
        int ncap = s->cap > 0 ? s->cap * 2 : 64;
        arc_input_event *arr = (arc_input_event *)realloc(s->events, (size_t)ncap * sizeof *arr);
        if (!arr) return -1;
        s->events = arr;
        s->cap = ncap;
    }
    s->events[s->count++] = *e;
    if (e->t_ms > s->max_t_ms) {
        s->max_t_ms = e->t_ms;
    }
    return 0;
}

static int str_eq_nocase(const char *a, const char *b)
{
    if (!a || !b) return 0;
    while (*a && *b) {
        int ca = tolower((unsigned char)*a);
        int cb = tolower((unsigned char)*b);
        if (ca != cb) return 0;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static const struct { const char *name; int key; } k_keys[] = {
    {"up", ARC_KEY_UP}, {"down", ARC_KEY_DOWN}, {"left", ARC_KEY_LEFT}, {"right", ARC_KEY_RIGHT},
    {"esc", ARC_KEY_ESC}, {"escape", ARC_KEY_ESC},
    {"space", ARC_KEY_SPACE}, {"enter", ARC_KEY_ENTER}, {"return", ARC_KEY_ENTER}, {"tab", ARC_KEY_TAB},
    {"lshift", ARC_KEY_LSHIFT}, {"lctrl", ARC_KEY_LCTRL},
    {"f5", ARC_KEY_F7}, {"f7", ARC_KEY_F7}, {"f9", ARC_KEY_F9},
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

static const struct { const char *name; int btn; } k_pad_btns[] = {
    {"a", ARC_PAD_A}, {"b", ARC_PAD_B}, {"x", ARC_PAD_X}, {"y", ARC_PAD_Y},
    {"lb", ARC_PAD_LB}, {"rb", ARC_PAD_RB}, {"back", ARC_PAD_BACK},
    {"start", ARC_PAD_START}, {"guide", ARC_PAD_GUIDE}, {"l3", ARC_PAD_L3},
    {"r3", ARC_PAD_R3}, {"dpad_up", ARC_PAD_DPAD_UP}, {"dpad_down", ARC_PAD_DPAD_DOWN},
    {"dpad_left", ARC_PAD_DPAD_LEFT}, {"dpad_right", ARC_PAD_DPAD_RIGHT},
    {"lt", ARC_PAD_LT}, {"rt", ARC_PAD_RT},
    {NULL, 0}
};

static const struct { const char *name; int btn; } k_mouse_btns[] = {
    {"left", ARC_MOUSE_LEFT}, {"right", ARC_MOUSE_RIGHT}, {"middle", ARC_MOUSE_MIDDLE},
    {"0", ARC_MOUSE_LEFT}, {"1", ARC_MOUSE_RIGHT}, {"2", ARC_MOUSE_MIDDLE},
    {NULL, 0}
};

static const struct { const char *name; int axis; } k_axes[] = {
    {"lx", ARC_PAD_AXIS_LX}, {"ly", ARC_PAD_AXIS_LY},
    {"rx", ARC_PAD_AXIS_RX}, {"ry", ARC_PAD_AXIS_RY},
    {NULL, 0}
};

static int find_key(const char *name)
{
    for (int i = 0; k_keys[i].name; i++) {
        if (str_eq_nocase(k_keys[i].name, name)) return k_keys[i].key;
    }
    return -1;
}

static int find_pad_btn(const char *name)
{
    for (int i = 0; k_pad_btns[i].name; i++) {
        if (str_eq_nocase(k_pad_btns[i].name, name)) return k_pad_btns[i].btn;
    }
    return -1;
}

static int find_mouse_btn(const char *name)
{
    for (int i = 0; k_mouse_btns[i].name; i++) {
        if (str_eq_nocase(k_mouse_btns[i].name, name)) return k_mouse_btns[i].btn;
    }
    return -1;
}

static int find_axis(const char *name)
{
    for (int i = 0; k_axes[i].name; i++) {
        if (str_eq_nocase(k_axes[i].name, name)) return k_axes[i].axis;
    }
    return -1;
}

static int parse_int(const char *s, int *out)
{
    if (!s || !*s) return -1;
    while (isspace((unsigned char)*s)) s++;
    if (!*s) return -1;
    char *end = NULL;
    errno = 0;
    long val = strtol(s, &end, 10);
    if (*end != '\0' || errno == ERANGE || val < INT_MIN || val > INT_MAX) return -1;
    *out = (int)val;
    return 0;
}

static int parse_u32(const char *s, uint32_t *out)
{
    if (!s || !*s) return -1;
    while (isspace((unsigned char)*s)) s++;
    if (*s == '-' || !*s) return -1;
    char *end = NULL;
    errno = 0;
    unsigned long val = strtoul(s, &end, 10);
    if (*end != '\0' || errno == ERANGE || val > UINT32_MAX) return -1;
    *out = (uint32_t)val;
    return 0;
}

int arc_input_script_load(arc_input_script *s, const char *path, int *err_line)
{
    if (err_line) *err_line = 0;
    if (!s || !path) return -1;

    FILE *f = fopen(path, "r");
    if (!f) return -1;

    char line[512];
    int line_no = 0;
    arc_input_script_init(s);

    while (fgets(line, sizeof line, f)) {
        line_no++;
        /* Strip comments if line starts with '#' */
        char *p = line;
        while (*p && isspace((unsigned char)*p)) p++;
        if (*p == '\0' || *p == '#') continue;

        /* Also strip trailing inline comment if preceded by space */
        char *hash = strchr(p, '#');
        if (hash) {
            *hash = '\0';
        }

        /* Tokenize line */
        char tokens[8][64];
        int num_tokens = 0;
        char *tok = strtok(p, " \t\r\n");
        while (tok && num_tokens < 8) {
            strncpy(tokens[num_tokens], tok, sizeof tokens[num_tokens] - 1);
            tokens[num_tokens][sizeof tokens[num_tokens] - 1] = '\0';
            num_tokens++;
            tok = strtok(NULL, " \t\r\n");
        }

        if (num_tokens == 0) continue;
        if (num_tokens < 2) {
            if (err_line) *err_line = line_no;
            fclose(f);
            arc_input_script_free(s);
            return -2;
        }

        uint32_t t_ms = 0;
        if (parse_u32(tokens[0], &t_ms) != 0) {
            if (err_line) *err_line = line_no;
            fclose(f);
            arc_input_script_free(s);
            return -2;
        }

        const char *kind = tokens[1];
        arc_input_event ev;
        memset(&ev, 0, sizeof ev);
        ev.t_ms = t_ms;

        if (strcmp(kind, "key_down") == 0 || strcmp(kind, "key_up") == 0) {
            if (num_tokens != 3) {
                if (err_line) *err_line = line_no;
                fclose(f);
                arc_input_script_free(s);
                return -2;
            }
            int k = find_key(tokens[2]);
            if (k < 0) {
                if (err_line) *err_line = line_no;
                fclose(f);
                arc_input_script_free(s);
                return -2;
            }
            ev.type = ARC_EV_KEY;
            ev.code = (uint16_t)k;
            ev.value = (strcmp(kind, "key_down") == 0 ? 1 : 0);
        } else if (strcmp(kind, "mouse_move") == 0) {
            if (num_tokens != 4) {
                if (err_line) *err_line = line_no;
                fclose(f);
                arc_input_script_free(s);
                return -2;
            }
            int x = 0, y = 0;
            if (parse_int(tokens[2], &x) != 0 || parse_int(tokens[3], &y) != 0) {
                if (err_line) *err_line = line_no;
                fclose(f);
                arc_input_script_free(s);
                return -2;
            }
            ev.type = ARC_EV_MOUSE_MOTION;
            ev.x = x;
            ev.y = y;
        } else if (strcmp(kind, "mouse_down") == 0 || strcmp(kind, "mouse_up") == 0) {
            if (num_tokens != 5) {
                if (err_line) *err_line = line_no;
                fclose(f);
                arc_input_script_free(s);
                return -2;
            }
            int b = find_mouse_btn(tokens[2]);
            int x = 0, y = 0;
            if (b < 0 || parse_int(tokens[3], &x) != 0 || parse_int(tokens[4], &y) != 0) {
                if (err_line) *err_line = line_no;
                fclose(f);
                arc_input_script_free(s);
                return -2;
            }
            ev.type = ARC_EV_MOUSE_BUTTON;
            ev.code = (uint16_t)b;
            ev.value = (strcmp(kind, "mouse_down") == 0 ? 1 : 0);
            ev.x = x;
            ev.y = y;
        } else if (strcmp(kind, "finger_down") == 0 || strcmp(kind, "finger_move") == 0 ||
                   strcmp(kind, "finger_up") == 0) {
            if (num_tokens != 5) {
                if (err_line) *err_line = line_no;
                fclose(f);
                arc_input_script_free(s);
                return -2;
            }
            int id = 0, x = 0, y = 0;
            if (parse_int(tokens[2], &id) != 0 || id < 0 || parse_int(tokens[3], &x) != 0 ||
                parse_int(tokens[4], &y) != 0) {
                if (err_line) *err_line = line_no;
                fclose(f);
                arc_input_script_free(s);
                return -2;
            }
            ev.type = ARC_EV_TOUCH;
            if (strcmp(kind, "finger_down") == 0) ev.code = ARC_TOUCH_DOWN;
            else if (strcmp(kind, "finger_move") == 0) ev.code = ARC_TOUCH_MOVE;
            else ev.code = ARC_TOUCH_UP;
            ev.value = id;
            ev.x = x;
            ev.y = y;
        } else if (strcmp(kind, "pad_button") == 0) {
            if (num_tokens != 5) {
                if (err_line) *err_line = line_no;
                fclose(f);
                arc_input_script_free(s);
                return -2;
            }
            int p = 0, v = 0;
            int b = find_pad_btn(tokens[3]);
            if (parse_int(tokens[2], &p) != 0 || p < 0 || p >= ARC_PLAYER_COUNT ||
                b < 0 || parse_int(tokens[4], &v) != 0 || (v != 0 && v != 1)) {
                if (err_line) *err_line = line_no;
                fclose(f);
                arc_input_script_free(s);
                return -2;
            }
            ev.type = ARC_EV_PAD_BUTTON;
            ev.device = (uint8_t)p;
            ev.code = (uint16_t)b;
            ev.value = v;
        } else if (strcmp(kind, "pad_axis") == 0) {
            if (num_tokens != 5) {
                if (err_line) *err_line = line_no;
                fclose(f);
                arc_input_script_free(s);
                return -2;
            }
            int p = 0, v = 0;
            int ax = find_axis(tokens[3]);
            if (parse_int(tokens[2], &p) != 0 || p < 0 || p >= ARC_PLAYER_COUNT ||
                ax < 0 || parse_int(tokens[4], &v) != 0 || v < -32768 || v > 32767) {
                if (err_line) *err_line = line_no;
                fclose(f);
                arc_input_script_free(s);
                return -2;
            }
            ev.type = ARC_EV_PAD_AXIS;
            ev.device = (uint8_t)p;
            ev.code = (uint16_t)ax;
            ev.value = v;
        } else {
            if (err_line) *err_line = line_no;
            fclose(f);
            arc_input_script_free(s);
            return -2;
        }

        if (append_event(s, &ev) != 0) {
            if (err_line) *err_line = line_no;
            fclose(f);
            arc_input_script_free(s);
            return -1;
        }
    }

    fclose(f);
    return 0;
}
