/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Engine action model (B-007, D-039).
 *
 * Platform-independent abstraction the game loop consumes. Translators (mouse+
 * keyboard, gamepad, touch) turn abstract device events into a stream of these
 * actions; the engine never sees SDL or a raw device.
 *
 * Determinism (D-025/D-026): action state is integer only. Cursor/scroll values
 * are whole pixels / whole steps in the 960x600 (or 800x600) render space, so an
 * identical input script yields a bit-identical action stream on x86_64 and
 * aarch64. No float appears in any field below.
 *
 * Couch co-op (D-012): every action carries a player id (0 = P1, 1 = P2). Which
 * physical device feeds which player is decided by the pad roster (detect.h);
 * this header only tags the action. */
#ifndef ARCPORT_INPUT_ACTION_H
#define ARCPORT_INPUT_ACTION_H
#include <stdint.h>

/* Player ids (D-012: one PC P1, one companion-driver P2). */
enum { ARC_P1 = 0, ARC_P2 = 1, ARC_PLAYER_COUNT = 2 };

/* Engine action kinds. The set the game loop reacts to. */
typedef enum {
    ARC_ACT_NONE = 0,
    ARC_ACT_CURSOR,       /* move/point cursor; x,y = absolute render-space pixel */
    ARC_ACT_PRIMARY_DOWN, /* primary (left) click press at the current cursor */
    ARC_ACT_PRIMARY_UP,
    ARC_ACT_SECONDARY_DOWN, /* secondary (right) click press */
    ARC_ACT_SECONDARY_UP,
    ARC_ACT_DRAG_BEGIN,   /* primary held and dragging; x,y = render-space pixel */
    ARC_ACT_DRAG_MOVE,
    ARC_ACT_DRAG_END,
    ARC_ACT_SCROLL,       /* camera scroll; x,y = signed step counts (arrows) */
    ARC_ACT_HOTKEY,       /* discrete command; code = arc_cmd */
    ARC_ACT_MENU,         /* open a menu/screen; code = arc_cmd (menu subset) */
    ARC_ACT_PAUSE,        /* break key: RT->pause, TB->end-turn handling (D-012 r2) */
    ARC_ACT_TYPE_COUNT
} arc_action_type;

/* Commands referenced by ARC_ACT_HOTKEY / ARC_ACT_MENU `code`. Menu subset
 * (open a screen) and command subset (one-shot) share one space so bindings can
 * target either; the defaults reproduce the arcanum-claw layout
 * (docs/settings-inventory.md). */
typedef enum {
    ARC_CMD_NONE = 0,
    /* menus / screens (ARC_ACT_MENU) */
    ARC_CMD_INVENTORY,
    ARC_CMD_CHARACTER,
    ARC_CMD_MAP,
    ARC_CMD_JOURNAL,
    ARC_CMD_LOGBOOK,
    ARC_CMD_OPTIONS,
    ARC_CMD_REST,
    ARC_CMD_CRAFTING,
    /* one-shot commands (ARC_ACT_HOTKEY) */
    ARC_CMD_ESC,
    ARC_CMD_QUICKSAVE,
    ARC_CMD_QUICKLOAD,
    ARC_CMD_TOGGLE_TB,       /* real-time / turn-based toggle (Start) */
    ARC_CMD_END_TURN,
    ARC_CMD_READY_WEAPON,
    ARC_CMD_CENTER_PLAYER,
    ARC_CMD_FOLLOWERS_CLOSER,
    ARC_CMD_FOLLOWERS_ATTACK,
    ARC_CMD_REGROUP,         /* co-op party pull (D-024) */
    ARC_CMD_RUN_TOGGLE,      /* Ctrl run-click */
    ARC_CMD_STAND_ATTACK,    /* Shift stand+attack */
    ARC_CMD_OSK,             /* on-screen/touch keyboard (handheld) */
    ARC_CMD_QUICKSLOT_1,
    ARC_CMD_QUICKSLOT_2,
    ARC_CMD_QUICKSLOT_3,
    ARC_CMD_QUICKSLOT_4,
    ARC_CMD_COUNT
} arc_cmd;

/* Modifier bits the translators OR into ARC_ACT_PRIMARY_DOWN/UP `code`
 * (otherwise unused for these kinds): a shift-held click addresses P2's
 * companion instead of P1 (couch co-op click-to-move, B-112). */
enum { ARC_PRIM_MOD_SHIFT = 0x0001 };

/* One engine action. 12 bytes, trivially copyable; no heap, no float. */
typedef struct {
    uint8_t  type;   /* arc_action_type */
    uint8_t  player; /* ARC_P1 / ARC_P2 */
    uint16_t code;   /* arc_cmd for HOTKEY/MENU; PRIMARY modifier bits (above) otherwise */
    int16_t  x, y;   /* render-space pixel (pointer) or signed steps (scroll) */
} arc_action;

/* Caller-owned output sink: translators append here, never allocate. Callers size
 * the buffer for a frame's worth of events. On overflow `dropped` is incremented so
 * callers can detect loss; a non-motion (edge) action arriving when full overwrites
 * a trailing motion action (CURSOR/DRAG_MOVE) rather than being lost, because a lost
 * edge (e.g. PRIMARY_UP) would leave the engine with a button stuck down.
 *
 * Single edges can still be lost if the queue is full of other edges. A press and
 * its release must therefore be pushed together with arc_action_push_pair(), which
 * is atomic (both queued or both dropped) so the engine never sees a down without
 * its up. As a backstop, a consumer should treat any `dropped > 0` as a signal to
 * release all held input for the affected player (an edge may have been lost). */
typedef struct {
    arc_action *buf;
    int         cap;
    int         len;
    int         dropped; /* actions lost to overflow since init */
} arc_action_queue;

static inline void arc_action_queue_init(arc_action_queue *q, arc_action *buf, int cap)
{
    q->buf = buf;
    q->cap = cap;
    q->len = 0;
    q->dropped = 0;
}

static inline void arc_action_push(arc_action_queue *q, arc_action a)
{
    if (q->len < q->cap) {
        q->buf[q->len++] = a;
        return;
    }
    q->dropped++;
    /* Keep edge actions: they carry state transitions; motion is superseded. */
    if (q->len > 0 && a.type != ARC_ACT_CURSOR && a.type != ARC_ACT_DRAG_MOVE) {
        uint8_t t = q->buf[q->len - 1].type;
        if (t == ARC_ACT_CURSOR || t == ARC_ACT_DRAG_MOVE)
            q->buf[q->len - 1] = a;
    }
}

/* Push a press/release pair atomically: both actions are queued or both are
 * dropped, so a down is never queued without its up (which would stick a button
 * down). Trailing motion actions (CURSOR/DRAG_MOVE) are evicted to make room, as
 * in arc_action_push, but only when that frees enough space for the whole pair;
 * otherwise the queue is left untouched and `dropped` is bumped by two. */
static inline void arc_action_push_pair(arc_action_queue *q, arc_action a, arc_action b)
{
    int room = q->cap - q->len;
    int keep = q->len; /* length after evicting trailing motion, if it helps */
    while (room < 2 && keep > 0 &&
           (q->buf[keep - 1].type == ARC_ACT_CURSOR ||
            q->buf[keep - 1].type == ARC_ACT_DRAG_MOVE)) {
        keep--; room++;
    }
    if (room < 2) { q->dropped += 2; return; }
    q->dropped += q->len - keep; /* count any motion we evicted */
    q->len = keep;
    q->buf[q->len++] = a;
    q->buf[q->len++] = b;
}

#endif /* ARCPORT_INPUT_ACTION_H */
