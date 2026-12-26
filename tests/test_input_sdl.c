/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SDL adapter tests (B-007, D-039). Exercises arc_input_sdl_translate / roster /
 * viewport without a display: translate() only reads SDL_Event fields, no SDL_Init. */
#include <stdio.h>
#include "platform/input_sdl.h"
#include "input/detect.h"
static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

int main(void)
{
    arc_input_event out[8];

    /* no roster: any pad maps to P1 */
    {
        arc_input_sdl a; arc_input_sdl_init(&a, 960, 600);
        SDL_Event e; e.type = SDL_CONTROLLERBUTTONDOWN;
        e.cbutton.button = SDL_CONTROLLER_BUTTON_A; e.cbutton.which = 7;
        int n = arc_input_sdl_translate(&a, &e, 0, out, 8);
        EXPECT(n == 1 && out[0].device == ARC_P1);
    }

    /* roster: an unassigned (3rd) controller is dropped, not folded onto P1 */
    {
        arc_input_sdl a; arc_input_sdl_init(&a, 960, 600);
        arc_pad_roster r; arc_pad_roster_init(&r);
        arc_pad_roster_add(&r, 100); arc_pad_roster_add(&r, 200);
        arc_input_sdl_set_roster(&a, &r, 0, NULL, 0);
        SDL_Event e; e.type = SDL_CONTROLLERBUTTONDOWN; e.cbutton.button = SDL_CONTROLLER_BUTTON_A;
        e.cbutton.which = 300; /* not in roster */
        EXPECT(arc_input_sdl_translate(&a, &e, 0, out, 8) == 0);
        e.cbutton.which = 200; /* P2 */
        int n = arc_input_sdl_translate(&a, &e, 0, out, 8);
        EXPECT(n == 1 && out[0].device == ARC_P2);
        /* axis from an unassigned controller is also dropped */
        SDL_Event ax; ax.type = SDL_CONTROLLERAXISMOTION;
        ax.caxis.axis = SDL_CONTROLLER_AXIS_LEFTX; ax.caxis.which = 300; ax.caxis.value = 30000;
        EXPECT(arc_input_sdl_translate(&a, &ax, 0, out, 8) == 0);
    }

    /* touch-synthesized mouse events (SDL_TOUCH_MOUSEID) are ignored; real ones pass */
    {
        arc_input_sdl a; arc_input_sdl_init(&a, 960, 600);
        SDL_Event m; m.type = SDL_MOUSEMOTION; m.motion.x = 10; m.motion.y = 10;
        m.motion.which = SDL_TOUCH_MOUSEID;
        EXPECT(arc_input_sdl_translate(&a, &m, 0, out, 8) == 0);
        m.motion.which = 0;
        EXPECT(arc_input_sdl_translate(&a, &m, 0, out, 8) == 1);
        SDL_Event b; b.type = SDL_MOUSEBUTTONDOWN; b.button.button = SDL_BUTTON_LEFT;
        b.button.x = 5; b.button.y = 5; b.button.which = SDL_TOUCH_MOUSEID;
        EXPECT(arc_input_sdl_translate(&a, &b, 0, out, 8) == 0);
        b.button.which = 0;
        EXPECT(arc_input_sdl_translate(&a, &b, 0, out, 8) == 1);
    }

    /* letterboxed viewport: a touch and a mouse at the same window position map to
       the same render pixel (touch must go through the fit rect, not raw scaling). */
    {
        arc_input_sdl a; arc_input_sdl_init(&a, 960, 600);
        arc_input_sdl_set_viewport(&a, 100, 0, 1720, 1200, 960, 600, 1920, 1200);
        SDL_Event m; m.type = SDL_MOUSEMOTION; m.motion.which = 0;
        m.motion.x = 960; m.motion.y = 600; /* window centre */
        arc_input_sdl_translate(&a, &m, 0, out, 8);
        int mx = out[0].x, my = out[0].y;
        SDL_Event f; f.type = SDL_FINGERDOWN; f.tfinger.fingerId = 1;
        f.tfinger.x = 0.5f; f.tfinger.y = 0.5f; /* 0.5 * 1920/1200 = same window centre */
        arc_input_sdl_translate(&a, &f, 0, out, 8);
        EXPECT(out[0].x == mx && out[0].y == my);
    }

    /* trigger edge is released + cleared when a slot's controller is replaced, so
       the replacement produces a fresh LT-down (not swallowed by stale state). */
    {
        arc_input_sdl a; arc_input_sdl_init(&a, 960, 600);
        arc_pad_roster r; arc_pad_roster_init(&r); arc_pad_roster_add(&r, 100); /* P1 = 100 */
        arc_input_sdl_set_roster(&a, &r, 0, out, 8);
        SDL_Event ax; ax.type = SDL_CONTROLLERAXISMOTION;
        ax.caxis.axis = SDL_CONTROLLER_AXIS_TRIGGERLEFT; ax.caxis.which = 100; ax.caxis.value = 30000;
        int n = arc_input_sdl_translate(&a, &ax, 0, out, 8);
        EXPECT(n == 1 && out[0].code == ARC_PAD_LT && out[0].value == 1 && a.trig_l[0] == 1);
        /* P1's controller swapped for pad 400 */
        arc_pad_roster r2; arc_pad_roster_init(&r2); arc_pad_roster_add(&r2, 400);
        int rel = arc_input_sdl_set_roster(&a, &r2, 50, out, 8);
        EXPECT(rel == 1 && out[0].code == ARC_PAD_LT && out[0].value == 0 && a.trig_l[0] == 0);
        ax.caxis.which = 400; ax.caxis.value = 30000;
        n = arc_input_sdl_translate(&a, &ax, 60, out, 8);
        EXPECT(n == 1 && out[0].code == ARC_PAD_LT && out[0].value == 1);
    }

    /* a changed slot releases ALL retained input, not just triggers: a held button
       gets an up event and a non-neutral stick axis gets a neutral event. */
    {
        arc_input_sdl a; arc_input_sdl_init(&a, 960, 600);
        arc_pad_roster r; arc_pad_roster_init(&r); arc_pad_roster_add(&r, 100); /* P1 = 100 */
        arc_input_sdl_set_roster(&a, &r, 0, out, 8);
        SDL_Event bd; bd.type = SDL_CONTROLLERBUTTONDOWN;
        bd.cbutton.button = SDL_CONTROLLER_BUTTON_A; bd.cbutton.which = 100;
        EXPECT(arc_input_sdl_translate(&a, &bd, 0, out, 8) == 1 && a.held_btn[0] != 0);
        SDL_Event ax; ax.type = SDL_CONTROLLERAXISMOTION;
        ax.caxis.axis = SDL_CONTROLLER_AXIS_RIGHTX; ax.caxis.which = 100; ax.caxis.value = 20000;
        EXPECT(arc_input_sdl_translate(&a, &ax, 0, out, 8) == 1 && a.axis[0][ARC_PAD_AXIS_RX] == 20000);
        /* controller removed */
        arc_pad_roster r2; arc_pad_roster_init(&r2);
        int rel = arc_input_sdl_set_roster(&a, &r2, 10, out, 8);
        int saw_a_up = 0, saw_rx_zero = 0;
        for (int k = 0; k < rel; k++) {
            if (out[k].type == ARC_EV_PAD_BUTTON && out[k].code == ARC_PAD_A && out[k].value == 0) saw_a_up = 1;
            if (out[k].type == ARC_EV_PAD_AXIS && out[k].code == ARC_PAD_AXIS_RX && out[k].value == 0) saw_rx_zero = 1;
        }
        EXPECT(rel == 2 && saw_a_up && saw_rx_zero);
        EXPECT(a.held_btn[0] == 0 && a.axis[0][ARC_PAD_AXIS_RX] == 0);
    }

    /* a short `cap` cannot drop a release: unreported releases are retained (slot not
       retired) and drained on the next call, so no trigger is left stuck after hotplug. */
    {
        arc_input_sdl a; arc_input_sdl_init(&a, 960, 600);
        arc_pad_roster r; arc_pad_roster_init(&r); arc_pad_roster_add(&r, 100);
        arc_input_sdl_set_roster(&a, &r, 0, out, 8);
        SDL_Event lt; lt.type = SDL_CONTROLLERAXISMOTION;
        lt.caxis.axis = SDL_CONTROLLER_AXIS_TRIGGERLEFT; lt.caxis.which = 100; lt.caxis.value = 30000;
        arc_input_sdl_translate(&a, &lt, 0, out, 8);
        SDL_Event rt; rt.type = SDL_CONTROLLERAXISMOTION;
        rt.caxis.axis = SDL_CONTROLLER_AXIS_TRIGGERRIGHT; rt.caxis.which = 100; rt.caxis.value = 30000;
        arc_input_sdl_translate(&a, &rt, 0, out, 8);
        EXPECT(a.trig_l[0] == 1 && a.trig_r[0] == 1);
        arc_pad_roster r2; arc_pad_roster_init(&r2);
        int rel1 = arc_input_sdl_set_roster(&a, &r2, 10, out, 1); /* room for only one */
        EXPECT(rel1 == 1);
        EXPECT((a.trig_l[0] == 0) != (a.trig_r[0] == 0)); /* exactly one still held */
        int rel2 = arc_input_sdl_set_roster(&a, &r2, 20, out, 8); /* drain the rest */
        EXPECT(rel2 == 1 && a.trig_l[0] == 0 && a.trig_r[0] == 0);
    }

    /* finger ids are remapped to small positive tokens: two SDL ids sharing the
       low 32 bits get distinct tokens, and an id that narrows to the touch
       layer's -1 sentinel still yields a positive token (codex #5). */
    {
        arc_input_sdl a; arc_input_sdl_init(&a, 960, 600);
        SDL_Event f; f.type = SDL_FINGERDOWN; f.tfinger.x = 0.5f; f.tfinger.y = 0.5f;
        f.tfinger.touchId = 1;
        f.tfinger.fingerId = (Sint64)0x100000001LL; /* low32 = 1 */
        EXPECT(arc_input_sdl_translate(&a, &f, 0, out, 8) == 1);
        int32_t tok_a = out[0].value;
        f.tfinger.fingerId = (Sint64)0x200000001LL; /* low32 = 1 (would alias) */
        EXPECT(arc_input_sdl_translate(&a, &f, 0, out, 8) == 1);
        int32_t tok_b = out[0].value;
        EXPECT(tok_a > 0 && tok_b > 0 && tok_a != tok_b);
        f.tfinger.fingerId = (Sint64)0xFFFFFFFFLL;  /* narrows to int32 -1 */
        EXPECT(arc_input_sdl_translate(&a, &f, 0, out, 8) == 1);
        EXPECT(out[0].value > 0);
        /* motion for an unknown finger is dropped (no down tracked) */
        SDL_Event mv; mv.type = SDL_FINGERMOTION; mv.tfinger.x = 0.5f; mv.tfinger.y = 0.5f;
        mv.tfinger.touchId = 1; mv.tfinger.fingerId = (Sint64)0xABCDEF12345LL;
        EXPECT(arc_input_sdl_translate(&a, &mv, 0, out, 8) == 0);
        /* up frees the slot so the token can be reused */
        SDL_Event up; up.type = SDL_FINGERUP; up.tfinger.x = 0.5f; up.tfinger.y = 0.5f;
        up.tfinger.touchId = 1; up.tfinger.fingerId = (Sint64)0x100000001LL;
        EXPECT(arc_input_sdl_translate(&a, &up, 0, out, 8) == 1 && out[0].value == tok_a);
    }

    /* a finger id is unique only within its touch device: two devices reusing the
       same finger id get distinct tokens, and an up on one does not free the other
       (CodeRabbit). */
    {
        arc_input_sdl a; arc_input_sdl_init(&a, 960, 600);
        SDL_Event f; f.type = SDL_FINGERDOWN; f.tfinger.x = 0.5f; f.tfinger.y = 0.5f;
        f.tfinger.touchId = 10; f.tfinger.fingerId = 1;
        EXPECT(arc_input_sdl_translate(&a, &f, 0, out, 8) == 1);
        int32_t tok_a = out[0].value;
        f.tfinger.touchId = 20; f.tfinger.fingerId = 1; /* same finger id, other device */
        EXPECT(arc_input_sdl_translate(&a, &f, 0, out, 8) == 1);
        int32_t tok_b = out[0].value;
        EXPECT(tok_a > 0 && tok_b > 0 && tok_a != tok_b);
        /* up on device 10 frees only tok_a; device 20's contact is still tracked */
        SDL_Event up; up.type = SDL_FINGERUP; up.tfinger.x = 0.5f; up.tfinger.y = 0.5f;
        up.tfinger.touchId = 10; up.tfinger.fingerId = 1;
        EXPECT(arc_input_sdl_translate(&a, &up, 0, out, 8) == 1 && out[0].value == tok_a);
        SDL_Event mv; mv.type = SDL_FINGERMOTION; mv.tfinger.x = 0.5f; mv.tfinger.y = 0.5f;
        mv.tfinger.touchId = 20; mv.tfinger.fingerId = 1;
        EXPECT(arc_input_sdl_translate(&a, &mv, 0, out, 8) == 1 && out[0].value == tok_b);
    }

    /* while a replaced slot still owes releases (set_roster could not drain them),
       events from the replacement controller are dropped, not stored/emitted into
       that slot (CodeRabbit). */
    {
        arc_input_sdl a; arc_input_sdl_init(&a, 960, 600);
        arc_pad_roster r; arc_pad_roster_init(&r); arc_pad_roster_add(&r, 100); /* P1 = 100 */
        arc_input_sdl_set_roster(&a, &r, 0, out, 8);
        SDL_Event bd; bd.type = SDL_CONTROLLERBUTTONDOWN;
        bd.cbutton.button = SDL_CONTROLLER_BUTTON_A; bd.cbutton.which = 100;
        EXPECT(arc_input_sdl_translate(&a, &bd, 0, out, 8) == 1 && a.held_btn[0] != 0);
        /* replace P1's pad with 400 but give no room to drain the held A */
        arc_pad_roster r2; arc_pad_roster_init(&r2); arc_pad_roster_add(&r2, 400);
        EXPECT(arc_input_sdl_set_roster(&a, &r2, 10, out, 0) == 0);
        EXPECT(a.slot_pad[0] == 100 && a.held_btn[0] != 0); /* slot not retired yet */
        /* an event from the replacement (400) is dropped while unsynced */
        SDL_Event bd2; bd2.type = SDL_CONTROLLERBUTTONDOWN;
        bd2.cbutton.button = SDL_CONTROLLER_BUTTON_B; bd2.cbutton.which = 400;
        EXPECT(arc_input_sdl_translate(&a, &bd2, 20, out, 8) == 0);
        EXPECT(!(a.held_btn[0] & (1u << ARC_PAD_B))); /* no state stored for 400 */
        /* and a late event from the old controller (100) is dropped too */
        bd.cbutton.which = 100;
        EXPECT(arc_input_sdl_translate(&a, &bd, 20, out, 8) == 0);
        /* drain the owed release; the slot syncs to 400, which now drives P1 */
        int rel = arc_input_sdl_set_roster(&a, &r2, 30, out, 8);
        EXPECT(rel == 1 && a.slot_pad[0] == 400 && a.held_btn[0] == 0);
        EXPECT(arc_input_sdl_translate(&a, &bd2, 40, out, 8) == 1 && out[0].device == ARC_P1);
    }

    if (!fails) puts("input_sdl: OK");
    return fails != 0;
}
