/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "platform/input_sdl.h"

static arc_input_event mk(uint8_t type, uint8_t device, uint16_t code,
                          int32_t value, int32_t x, int32_t y, uint32_t t_ms);

void arc_input_sdl_init(arc_input_sdl *a, int render_w, int render_h)
{
    a->render_w = render_w > 0 ? render_w : 960;
    a->render_h = render_h > 0 ? render_h : 600;
    a->rx = 0; a->ry = 0; a->rw = a->render_w; a->rh = a->render_h;
    a->window_w = a->render_w; a->window_h = a->render_h;
    a->trig_threshold = 16384; /* half-press */
    a->roster = NULL;
    for (int i = 0; i < ARC_PLAYER_COUNT; i++) {
        a->trig_l[i] = 0; a->trig_r[i] = 0;
        a->held_btn[i] = 0;
        for (int ax = 0; ax < ARC_PAD_AXIS_COUNT; ax++) a->axis[i][ax] = 0;
        a->slot_pad[i] = ARC_INPUT_NO_PLAYER;
    }
    for (int i = 0; i < ARC_SDL_MAX_FINGERS; i++) {
        a->finger_touch[i] = 0;
        a->finger_id[i] = 0;
        a->finger_used[i] = 0;
    }
}

void arc_input_sdl_set_viewport(arc_input_sdl *a, int rx, int ry, int rw, int rh,
                                int render_w, int render_h,
                                int window_w, int window_h)
{
    a->rx = rx; a->ry = ry;
    a->rw = rw > 0 ? rw : 1;
    a->rh = rh > 0 ? rh : 1;
    a->render_w = render_w > 0 ? render_w : a->render_w;
    a->render_h = render_h > 0 ? render_h : a->render_h;
    a->window_w = window_w > 0 ? window_w : a->rw;
    a->window_h = window_h > 0 ? window_h : a->rh;
}

int arc_input_sdl_set_roster(arc_input_sdl *a, const arc_pad_roster *r,
                             uint32_t t_ms, arc_input_event *out, int cap)
{
    int n = 0;
    for (int i = 0; i < ARC_PLAYER_COUNT; i++) {
        int32_t new_id = r ? r->pad_id[i] : ARC_INPUT_NO_PLAYER;
        if (new_id == a->slot_pad[i]) continue; /* same controller: keep edge state */
        /* Slot's controller changed (removed/replaced). The downstream translator
           (arc_pad_feed) holds every button until a button-up and every axis until a
           neutral value; SDL emits neither on unplug, so a vanished controller would
           leave primary/secondary/drag/scroll stuck. Release everything this slot has
           active: held buttons, LT/RT trigger edges, and non-neutral stick axes.
           Anything that will not fit in `out` is left set and slot_pad is NOT advanced,
           so the next call re-detects the change and drains the rest -- a release is
           never discarded (which would strand a button or axis down). */
        int pending = 0;
        for (int bb = 0; bb < ARC_PAD_BTN_COUNT; bb++) {
            uint32_t bit = 1u << bb;
            if (!(a->held_btn[i] & bit)) continue;
            if (out && n < cap) {
                out[n++] = mk(ARC_EV_PAD_BUTTON, (uint8_t)i, (uint16_t)bb, 0, 0, 0, t_ms);
                a->held_btn[i] &= ~bit;
            } else {
                pending = 1;
            }
        }
        if (a->trig_l[i]) {
            if (out && n < cap) {
                out[n++] = mk(ARC_EV_PAD_BUTTON, (uint8_t)i, ARC_PAD_LT, 0, 0, 0, t_ms);
                a->trig_l[i] = 0;
            } else {
                pending = 1;
            }
        }
        if (a->trig_r[i]) {
            if (out && n < cap) {
                out[n++] = mk(ARC_EV_PAD_BUTTON, (uint8_t)i, ARC_PAD_RT, 0, 0, 0, t_ms);
                a->trig_r[i] = 0;
            } else {
                pending = 1;
            }
        }
        for (int ax = 0; ax < ARC_PAD_AXIS_COUNT; ax++) {
            if (a->axis[i][ax] == 0) continue;
            if (out && n < cap) {
                out[n++] = mk(ARC_EV_PAD_AXIS, (uint8_t)i, (uint16_t)ax, 0, 0, 0, t_ms);
                a->axis[i][ax] = 0;
            } else {
                pending = 1;
            }
        }
        if (!pending)
            a->slot_pad[i] = new_id;
    }
    a->roster = r;
    return n;
}

/* Map a window pixel into clamped render space. */
static int map_x(const arc_input_sdl *a, int wx)
{
    int v = (int)((long)(wx - a->rx) * a->render_w / a->rw);
    if (v < 0) v = 0;
    if (v > a->render_w - 1) v = a->render_w - 1;
    return v;
}
static int map_y(const arc_input_sdl *a, int wy)
{
    int v = (int)((long)(wy - a->ry) * a->render_h / a->rh);
    if (v < 0) v = 0;
    if (v > a->render_h - 1) v = a->render_h - 1;
    return v;
}

/* Player for a pad instance. With no roster everything is P1; with a roster an
 * unassigned controller returns ARC_INPUT_NO_PLAYER so the caller drops its events
 * (a 3rd pad or a removed pad's queued events must not drive P1).
 *
 * Also drop events while a slot's roster mapping and slot_pad disagree: when
 * set_roster could not drain all releases for a replaced controller it keeps the
 * old slot_pad and defers retiring the slot. Until it is synchronized, accepting
 * the replacement's events would record state in a slot that still owes releases
 * for the old controller, so a later drain would emit a release for the
 * replacement's held input (CodeRabbit). */
static int pad_player(const arc_input_sdl *a, int32_t which)
{
    if (!a->roster) return 0;
    int pl = arc_pad_roster_player_of(a->roster, which);
    if (pl < 0 || a->slot_pad[pl] != which)
        return ARC_INPUT_NO_PLAYER;
    return pl;
}

/* Map an SDL contact (touch device + finger id) to a small positive token
 * (1..ARC_SDL_MAX_FINGERS). A finger id is only unique within its touch device,
 * so both are matched -- else two devices reusing an id would share one token and
 * either's up would free the other (CodeRabbit). down: claim/reuse a slot; move:
 * look up; up: look up and free. Returns -1 if the contact is unknown (motion/up
 * with no matching down) or the table is full. */
static int32_t finger_token(arc_input_sdl *a, int64_t touch, int64_t id, uint8_t phase)
{
    for (int i = 0; i < ARC_SDL_MAX_FINGERS; i++) {
        if (a->finger_used[i] && a->finger_touch[i] == touch && a->finger_id[i] == id) {
            if (phase == ARC_TOUCH_UP) a->finger_used[i] = 0;
            return i + 1;
        }
    }
    if (phase != ARC_TOUCH_DOWN) return -1; /* move/up before a tracked down */
    for (int i = 0; i < ARC_SDL_MAX_FINGERS; i++) {
        if (!a->finger_used[i]) {
            a->finger_used[i] = 1;
            a->finger_touch[i] = touch;
            a->finger_id[i] = id;
            return i + 1;
        }
    }
    return -1; /* table full: drop this contact */
}

static int map_key(SDL_Scancode sc)
{
    switch (sc) {
    case SDL_SCANCODE_UP:     return ARC_KEY_UP;
    case SDL_SCANCODE_DOWN:   return ARC_KEY_DOWN;
    case SDL_SCANCODE_LEFT:   return ARC_KEY_LEFT;
    case SDL_SCANCODE_RIGHT:  return ARC_KEY_RIGHT;
    case SDL_SCANCODE_ESCAPE: return ARC_KEY_ESC;
    case SDL_SCANCODE_SPACE:  return ARC_KEY_SPACE;
    case SDL_SCANCODE_RETURN: return ARC_KEY_ENTER;
    case SDL_SCANCODE_TAB:    return ARC_KEY_TAB;
    case SDL_SCANCODE_LSHIFT: return ARC_KEY_LSHIFT;
    case SDL_SCANCODE_LCTRL:  return ARC_KEY_LCTRL;
    case SDL_SCANCODE_RCTRL:  return ARC_KEY_RCTRL;
    case SDL_SCANCODE_RSHIFT: return ARC_KEY_RSHIFT;
    case SDL_SCANCODE_F7:     return ARC_KEY_F7;
    case SDL_SCANCODE_F5:     return ARC_KEY_F7;
    case SDL_SCANCODE_F9:     return ARC_KEY_F9;
    case SDL_SCANCODE_1:      return ARC_KEY_1;
    case SDL_SCANCODE_2:      return ARC_KEY_2;
    case SDL_SCANCODE_3:      return ARC_KEY_3;
    case SDL_SCANCODE_4:      return ARC_KEY_4;
    case SDL_SCANCODE_5:      return ARC_KEY_5;
    case SDL_SCANCODE_6:      return ARC_KEY_6;
    case SDL_SCANCODE_7:      return ARC_KEY_7;
    case SDL_SCANCODE_8:      return ARC_KEY_8;
    case SDL_SCANCODE_I:      return ARC_KEY_I;
    case SDL_SCANCODE_C:      return ARC_KEY_C;
    case SDL_SCANCODE_M:      return ARC_KEY_M;
    case SDL_SCANCODE_J:      return ARC_KEY_J;
    case SDL_SCANCODE_L:      return ARC_KEY_L;
    case SDL_SCANCODE_O:      return ARC_KEY_O;
    case SDL_SCANCODE_R:      return ARC_KEY_R;
    case SDL_SCANCODE_E:      return ARC_KEY_E;
    case SDL_SCANCODE_B:      return ARC_KEY_B;
    case SDL_SCANCODE_G:      return ARC_KEY_G;
    case SDL_SCANCODE_W:      return ARC_KEY_W;
    case SDL_SCANCODE_A:      return ARC_KEY_A;
    case SDL_SCANCODE_S:      return ARC_KEY_S;
    case SDL_SCANCODE_D:      return ARC_KEY_D;
    case SDL_SCANCODE_F10:    return ARC_KEY_F10;
    case SDL_SCANCODE_F11:    return ARC_KEY_F11;
    case SDL_SCANCODE_T:      return ARC_KEY_T;
    case SDL_SCANCODE_9:      return ARC_KEY_9;
    case SDL_SCANCODE_0:      return ARC_KEY_0;
    default:                  return ARC_KEY_NONE;
    }
}

static int map_pad_button(Uint8 b)
{
    switch (b) {
    case SDL_CONTROLLER_BUTTON_A:             return ARC_PAD_A;
    case SDL_CONTROLLER_BUTTON_B:             return ARC_PAD_B;
    case SDL_CONTROLLER_BUTTON_X:             return ARC_PAD_X;
    case SDL_CONTROLLER_BUTTON_Y:             return ARC_PAD_Y;
    case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:  return ARC_PAD_LB;
    case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return ARC_PAD_RB;
    case SDL_CONTROLLER_BUTTON_BACK:          return ARC_PAD_BACK;
    case SDL_CONTROLLER_BUTTON_START:         return ARC_PAD_START;
    case SDL_CONTROLLER_BUTTON_GUIDE:         return ARC_PAD_GUIDE;
    case SDL_CONTROLLER_BUTTON_LEFTSTICK:     return ARC_PAD_L3;
    case SDL_CONTROLLER_BUTTON_RIGHTSTICK:    return ARC_PAD_R3;
    case SDL_CONTROLLER_BUTTON_DPAD_UP:       return ARC_PAD_DPAD_UP;
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN:     return ARC_PAD_DPAD_DOWN;
    case SDL_CONTROLLER_BUTTON_DPAD_LEFT:     return ARC_PAD_DPAD_LEFT;
    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:    return ARC_PAD_DPAD_RIGHT;
    default:                                  return -1;
    }
}

static arc_input_event mk(uint8_t type, uint8_t device, uint16_t code,
                          int32_t value, int32_t x, int32_t y, uint32_t t_ms)
{
    arc_input_event e;
    e.type = type; e.device = device; e.code = code;
    e.value = value; e.x = x; e.y = y; e.t_ms = t_ms;
    return e;
}

int arc_input_sdl_translate(arc_input_sdl *a, const SDL_Event *e, uint32_t t_ms,
                            arc_input_event *out, int cap)
{
    if (cap <= 0) return 0;
    switch (e->type) {
    case SDL_MOUSEMOTION:
        /* SDL synthesizes mouse events from touch (SDL_TOUCH_MOUSEID); we already
           translate the SDL_FINGER* events, so drop the synthetic duplicate. */
        if (e->motion.which == SDL_TOUCH_MOUSEID) return 0;
        out[0] = mk(ARC_EV_MOUSE_MOTION, 0, 0, 0,
                    map_x(a, e->motion.x), map_y(a, e->motion.y), t_ms);
        return 1;
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP: {
        if (e->button.which == SDL_TOUCH_MOUSEID) return 0; /* touch-synthesized: see above */
        int btn = e->button.button == SDL_BUTTON_LEFT ? ARC_MOUSE_LEFT
                : e->button.button == SDL_BUTTON_RIGHT ? ARC_MOUSE_RIGHT
                : e->button.button == SDL_BUTTON_MIDDLE ? ARC_MOUSE_MIDDLE : -1;
        if (btn < 0) return 0;
        out[0] = mk(ARC_EV_MOUSE_BUTTON, 0, (uint16_t)btn,
                    e->type == SDL_MOUSEBUTTONDOWN, map_x(a, e->button.x),
                    map_y(a, e->button.y), t_ms);
        return 1;
    }
    case SDL_MOUSEWHEEL: {
        int dir = (e->wheel.direction == SDL_MOUSEWHEEL_FLIPPED) ? -1 : 1;
        out[0] = mk(ARC_EV_MOUSE_WHEEL, 0, 0, 0,
                    dir * e->wheel.x, dir * e->wheel.y, t_ms);
        return 1;
    }
    case SDL_KEYDOWN:
    case SDL_KEYUP: {
        if (e->key.repeat) return 0; /* drop auto-repeat; translators want edges */
        int k = map_key(e->key.keysym.scancode);
        if (k == ARC_KEY_NONE) return 0;
        out[0] = mk(ARC_EV_KEY, 0, (uint16_t)k, e->type == SDL_KEYDOWN, 0, 0, t_ms);
        return 1;
    }
    case SDL_CONTROLLERBUTTONDOWN:
    case SDL_CONTROLLERBUTTONUP: {
        int b = map_pad_button(e->cbutton.button);
        if (b < 0) return 0;
        int pl = pad_player(a, e->cbutton.which);
        if (pl < 0) return 0; /* unassigned controller: drop */
        int down = e->type == SDL_CONTROLLERBUTTONDOWN;
        /* Track held buttons so a hotplug can release them (see set_roster). */
        if (down) a->held_btn[pl] |= (uint32_t)(1u << b);
        else      a->held_btn[pl] &= ~(uint32_t)(1u << b);
        out[0] = mk(ARC_EV_PAD_BUTTON, (uint8_t)pl, (uint16_t)b, down, 0, 0, t_ms);
        return 1;
    }
    case SDL_CONTROLLERAXISMOTION: {
        int pl = pad_player(a, e->caxis.which);
        if (pl < 0) return 0; /* unassigned controller: drop */
        uint8_t dev = (uint8_t)pl;
        /* Remember the latest stick value so a hotplug can neutralize it (see
           set_roster). Triggers are tracked by trig_l/trig_r below, not here. */
        switch (e->caxis.axis) {
        case SDL_CONTROLLER_AXIS_LEFTX:
            a->axis[pl][ARC_PAD_AXIS_LX] = (int16_t)e->caxis.value;
            out[0] = mk(ARC_EV_PAD_AXIS, dev, ARC_PAD_AXIS_LX, e->caxis.value, 0, 0, t_ms);
            return 1;
        case SDL_CONTROLLER_AXIS_LEFTY:
            a->axis[pl][ARC_PAD_AXIS_LY] = (int16_t)e->caxis.value;
            out[0] = mk(ARC_EV_PAD_AXIS, dev, ARC_PAD_AXIS_LY, e->caxis.value, 0, 0, t_ms);
            return 1;
        case SDL_CONTROLLER_AXIS_RIGHTX:
            a->axis[pl][ARC_PAD_AXIS_RX] = (int16_t)e->caxis.value;
            out[0] = mk(ARC_EV_PAD_AXIS, dev, ARC_PAD_AXIS_RX, e->caxis.value, 0, 0, t_ms);
            return 1;
        case SDL_CONTROLLER_AXIS_RIGHTY:
            a->axis[pl][ARC_PAD_AXIS_RY] = (int16_t)e->caxis.value;
            out[0] = mk(ARC_EV_PAD_AXIS, dev, ARC_PAD_AXIS_RY, e->caxis.value, 0, 0, t_ms);
            return 1;
        case SDL_CONTROLLER_AXIS_TRIGGERLEFT: {
            uint8_t now = e->caxis.value >= a->trig_threshold;
            if (now != a->trig_l[pl]) {
                a->trig_l[pl] = now;
                out[0] = mk(ARC_EV_PAD_BUTTON, dev, ARC_PAD_LT, now, 0, 0, t_ms);
                return 1;
            }
            return 0;
        }
        case SDL_CONTROLLER_AXIS_TRIGGERRIGHT: {
            uint8_t now = e->caxis.value >= a->trig_threshold;
            if (now != a->trig_r[pl]) {
                a->trig_r[pl] = now;
                out[0] = mk(ARC_EV_PAD_BUTTON, dev, ARC_PAD_RT, now, 0, 0, t_ms);
                return 1;
            }
            return 0;
        }
        default: return 0;
        }
    }
    case SDL_FINGERDOWN:
    case SDL_FINGERUP:
    case SDL_FINGERMOTION: {
        uint8_t phase = e->type == SDL_FINGERDOWN ? ARC_TOUCH_DOWN
                      : e->type == SDL_FINGERUP ? ARC_TOUCH_UP : ARC_TOUCH_MOVE;
        /* Narrowing SDL's 64-bit fingerId straight to int32 could alias two
           fingers or collide with the touch layer's negative sentinel; remap to a
           small positive token instead. */
        int32_t tok = finger_token(a, (int64_t)e->tfinger.touchId,
                                   (int64_t)e->tfinger.fingerId, phase);
        if (tok < 0) return 0; /* untracked finger or table full: drop */
        /* tfinger.x/y are normalized to the window: scale to window pixels, then
           apply the fit rect via map_x/map_y so touch and mouse at the same window
           position land on the same render pixel (letterbox-correct). */
        int wx = (int)(e->tfinger.x * (float)a->window_w);
        int wy = (int)(e->tfinger.y * (float)a->window_h);
        out[0] = mk(ARC_EV_TOUCH, 0, phase, tok,
                    map_x(a, wx), map_y(a, wy), t_ms);
        return 1;
    }
    default:
        return 0;
    }
}
