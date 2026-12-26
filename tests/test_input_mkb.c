/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdio.h>
#include "input/mouse_kbd.h"
static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static arc_action buf[64];
static arc_action_queue q;
static arc_mkb s;
static arc_bindings b;

static void reset(void) { arc_action_queue_init(&q, buf, 64); }
static int cnt(uint8_t t) { int n = 0; for (int i = 0; i < q.len; i++) if (q.buf[i].type == t) n++; return n; }
static arc_action *last(uint8_t t) { arc_action *r = NULL; for (int i = 0; i < q.len; i++) if (q.buf[i].type == t) r = &q.buf[i]; return r; }

static arc_input_event motion(int x, int y) { arc_input_event e = {0}; e.type = ARC_EV_MOUSE_MOTION; e.x = x; e.y = y; return e; }
static arc_input_event mbtn(int code, int down) { arc_input_event e = {0}; e.type = ARC_EV_MOUSE_BUTTON; e.code = (uint16_t)code; e.value = down; return e; }
static arc_input_event key(int code, int down) { arc_input_event e = {0}; e.type = ARC_EV_KEY; e.code = (uint16_t)code; e.value = down; return e; }

int main(void)
{
    arc_bindings_defaults(&b);
    arc_mkb_init(&s, ARC_P1);

    /* motion -> cursor */
    reset();
    arc_mkb_feed(&s, &(arc_input_event){0}, &b, &q); /* NONE ignored */
    { arc_input_event e = motion(100, 50); arc_mkb_feed(&s, &e, &b, &q); }
    arc_action *c = last(ARC_ACT_CURSOR);
    EXPECT(c && c->x == 100 && c->y == 50 && c->player == ARC_P1);

    /* left down, move (drag), up (drag end) */
    reset();
    { arc_input_event e = mbtn(ARC_MOUSE_LEFT, 1); arc_mkb_feed(&s, &e, &b, &q); }
    EXPECT(cnt(ARC_ACT_PRIMARY_DOWN) == 1);
    { arc_input_event e = motion(120, 60); arc_mkb_feed(&s, &e, &b, &q); }
    EXPECT(cnt(ARC_ACT_DRAG_BEGIN) == 1);
    { arc_input_event e = motion(130, 70); arc_mkb_feed(&s, &e, &b, &q); }
    EXPECT(cnt(ARC_ACT_DRAG_MOVE) == 1);
    { arc_input_event e = mbtn(ARC_MOUSE_LEFT, 0); arc_mkb_feed(&s, &e, &b, &q); }
    EXPECT(cnt(ARC_ACT_DRAG_END) == 1 && cnt(ARC_ACT_PRIMARY_UP) == 0);

    /* plain click (no motion) */
    reset();
    { arc_input_event e = mbtn(ARC_MOUSE_LEFT, 1); arc_mkb_feed(&s, &e, &b, &q); }
    { arc_input_event e = mbtn(ARC_MOUSE_LEFT, 0); arc_mkb_feed(&s, &e, &b, &q); }
    EXPECT(cnt(ARC_ACT_PRIMARY_DOWN) == 1 && cnt(ARC_ACT_PRIMARY_UP) == 1 && cnt(ARC_ACT_DRAG_END) == 0);

    /* right click down/up */
    reset();
    { arc_input_event e = mbtn(ARC_MOUSE_RIGHT, 1); arc_mkb_feed(&s, &e, &b, &q); }
    { arc_input_event e = mbtn(ARC_MOUSE_RIGHT, 0); arc_mkb_feed(&s, &e, &b, &q); }
    EXPECT(cnt(ARC_ACT_SECONDARY_DOWN) == 1 && cnt(ARC_ACT_SECONDARY_UP) == 1);

    /* wheel -> scroll */
    reset();
    { arc_input_event e = {0}; e.type = ARC_EV_MOUSE_WHEEL; e.x = 0; e.y = 3; arc_mkb_feed(&s, &e, &b, &q); }
    { arc_action *sc = last(ARC_ACT_SCROLL); EXPECT(sc && sc->y == 3); }

    /* keys: hotkey, menu, pause; up-edge ignored for discrete keys */
    reset();
    { arc_input_event e = key(ARC_KEY_F7, 1); arc_mkb_feed(&s, &e, &b, &q); }
    { arc_action *a = last(ARC_ACT_HOTKEY); EXPECT(a && a->code == ARC_CMD_QUICKSAVE); }
    { arc_input_event e = key(ARC_KEY_I, 1); arc_mkb_feed(&s, &e, &b, &q); }
    { arc_action *a = last(ARC_ACT_MENU); EXPECT(a && a->code == ARC_CMD_INVENTORY); }
    { arc_input_event e = key(ARC_KEY_SPACE, 1); arc_mkb_feed(&s, &e, &b, &q); }
    EXPECT(cnt(ARC_ACT_PAUSE) == 1);
    reset();
    { arc_input_event e = key(ARC_KEY_F7, 0); arc_mkb_feed(&s, &e, &b, &q); } /* up edge */
    EXPECT(q.len == 0);

    /* held arrow scrolls continuously: feed down-edge, then each update tick
       emits one scroll step until the key is released (codex #2). */
    {
        arc_mkb_init(&s, ARC_P1);
        reset();
        arc_input_event e = key(ARC_KEY_UP, 1); arc_mkb_feed(&s, &e, &b, &q);
        EXPECT(cnt(ARC_ACT_SCROLL) == 0); /* feed alone emits nothing now */
        arc_mkb_update(&s, 16, &b, &q);
        arc_mkb_update(&s, 32, &b, &q);
        EXPECT(cnt(ARC_ACT_SCROLL) == 2);
        { arc_action *a = last(ARC_ACT_SCROLL); EXPECT(a && a->x == 0 && a->y == -1); }
        arc_input_event u = key(ARC_KEY_UP, 0); arc_mkb_feed(&s, &u, &b, &q);
        reset();
        arc_mkb_update(&s, 48, &b, &q); /* released: no more steps */
        EXPECT(cnt(ARC_ACT_SCROLL) == 0);
        /* opposite directions held together cancel */
        reset();
        arc_input_event d = key(ARC_KEY_DOWN, 1); arc_mkb_feed(&s, &d, &b, &q);
        arc_input_event up2 = key(ARC_KEY_UP, 1); arc_mkb_feed(&s, &up2, &b, &q);
        arc_mkb_update(&s, 64, &b, &q);
        EXPECT(cnt(ARC_ACT_SCROLL) == 0);
    }

    /* mouse button adopts the event's coordinates: a click with no preceding
       motion lands at the click point, not the (0,0) init position (codex #4). */
    {
        arc_mkb_init(&s, ARC_P1);
        reset();
        arc_input_event e = {0}; e.type = ARC_EV_MOUSE_BUTTON;
        e.code = ARC_MOUSE_LEFT; e.value = 1; e.x = 321; e.y = 123;
        arc_mkb_feed(&s, &e, &b, &q);
        arc_action *d = last(ARC_ACT_PRIMARY_DOWN);
        EXPECT(d && d->x == 321 && d->y == 123);
    }

    /* two physical buttons bound to primary: DOWN fires on the first press and
       UP/DRAG_END only on the last release -- releasing one while the other is
       held must NOT end the primary (codex re-review #1). */
    {
        arc_bindings bo; arc_bindings_defaults(&bo);
        bo.mouse[ARC_MOUSE_MIDDLE].type = ARC_ACT_PRIMARY_DOWN; /* middle also = primary */
        arc_mkb_init(&s, ARC_P1);
        reset();
        { arc_input_event e = mbtn(ARC_MOUSE_LEFT, 1);   arc_mkb_feed(&s, &e, &bo, &q); }
        { arc_input_event e = mbtn(ARC_MOUSE_MIDDLE, 1); arc_mkb_feed(&s, &e, &bo, &q); }
        EXPECT(cnt(ARC_ACT_PRIMARY_DOWN) == 1); /* only the first press emits DOWN */
        { arc_input_event e = mbtn(ARC_MOUSE_MIDDLE, 0); arc_mkb_feed(&s, &e, &bo, &q); }
        EXPECT(cnt(ARC_ACT_PRIMARY_UP) == 0 && cnt(ARC_ACT_DRAG_END) == 0); /* left still held */
        { arc_input_event e = motion(50, 40); arc_mkb_feed(&s, &e, &bo, &q); }
        EXPECT(cnt(ARC_ACT_DRAG_BEGIN) == 1 && cnt(ARC_ACT_CURSOR) == 0); /* still primary -> drag */
        { arc_input_event e = mbtn(ARC_MOUSE_LEFT, 0); arc_mkb_feed(&s, &e, &bo, &q); }
        EXPECT(cnt(ARC_ACT_DRAG_END) == 1); /* last release ends it */
    }

    /* same for secondary: overlapping buttons bound to secondary (codex #1). */
    {
        arc_bindings bo; arc_bindings_defaults(&bo);
        bo.mouse[ARC_MOUSE_MIDDLE].type = ARC_ACT_SECONDARY_DOWN;
        arc_mkb_init(&s, ARC_P1);
        reset();
        { arc_input_event e = mbtn(ARC_MOUSE_RIGHT, 1);  arc_mkb_feed(&s, &e, &bo, &q); }
        { arc_input_event e = mbtn(ARC_MOUSE_MIDDLE, 1); arc_mkb_feed(&s, &e, &bo, &q); }
        EXPECT(cnt(ARC_ACT_SECONDARY_DOWN) == 1);
        { arc_input_event e = mbtn(ARC_MOUSE_RIGHT, 0);  arc_mkb_feed(&s, &e, &bo, &q); }
        EXPECT(cnt(ARC_ACT_SECONDARY_UP) == 0); /* middle still held */
        { arc_input_event e = mbtn(ARC_MOUSE_MIDDLE, 0); arc_mkb_feed(&s, &e, &bo, &q); }
        EXPECT(cnt(ARC_ACT_SECONDARY_UP) == 1);
    }

    /* two keys bound to the same scroll direction: releasing one must not stop the
       scroll while the other is held (codex re-review #2 / CodeRabbit). */
    {
        arc_bindings bo; arc_bindings_defaults(&bo);
        bo.key[ARC_KEY_UP].type = ARC_ACT_SCROLL;    bo.key[ARC_KEY_UP].code = 1;    /* up */
        bo.key[ARC_KEY_ENTER].type = ARC_ACT_SCROLL; bo.key[ARC_KEY_ENTER].code = 1; /* up */
        arc_mkb_init(&s, ARC_P1);
        reset();
        { arc_input_event e = key(ARC_KEY_UP, 1);    arc_mkb_feed(&s, &e, &bo, &q); }
        { arc_input_event e = key(ARC_KEY_ENTER, 1); arc_mkb_feed(&s, &e, &bo, &q); }
        { arc_input_event e = key(ARC_KEY_UP, 0);    arc_mkb_feed(&s, &e, &bo, &q); } /* release one */
        reset();
        arc_mkb_update(&s, 16, &bo, &q);
        { arc_action *a = last(ARC_ACT_SCROLL); EXPECT(a && a->x == 0 && a->y == -1); } /* still up */
        { arc_input_event e = key(ARC_KEY_ENTER, 0); arc_mkb_feed(&s, &e, &bo, &q); } /* release other */
        reset();
        arc_mkb_update(&s, 32, &bo, &q);
        EXPECT(cnt(ARC_ACT_SCROLL) == 0); /* now stopped */
    }

    if (!fails) puts("input_mkb: OK");
    return fails != 0;
}
