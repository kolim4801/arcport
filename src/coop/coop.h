/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Couch co-op leash + camera (B-040).
 *
 * Pure, deterministic simulation module: single simulation, single camera
 * centred on P1, single 960x600 view (D-035 — no split-screen, no second
 * render target). P2 drives one companion slot that is leashed inside P1's
 * visibility as an every-tick invariant (D-012, D-024).
 *
 * Documented leash rule (COUCH-COOP-PLAN.md / docs/plan/coop.md, D-024):
 *   - P2's companion move target is clamped to visible+walkable tiles. Co-op
 *     visibility is the PC visibility (LOS/radius) INTERSECTED with the
 *     on-screen viewport (D-017 "LOS n on-screen"): a tile within range but off
 *     the clamped screen is not visible.
 *   - A P1 move that would push the companion out of visibility is HELD at the
 *     boundary (blocked) while the companion auto-follows on valid pathing;
 *     the companion is never teleported through walls. Auto-follow and
 *     out-of-range catch-up use a deterministic bounded detour planner, so a
 *     single blocking tile does not strand a companion that has a route.
 *   - Companion movement is a companion action: in turn-based mode the
 *     catch-up and `regroup` pull only advance on P2's own turn, and the global
 *     break pauses them (D-012 rule 2).
 *   - `regroup` pulls the party; "wait here" releases the slot (no soft-lock);
 *     map transitions move the whole party as the original does.
 *
 * Integer math only (no float in state, D-026), no per-tick heap allocation,
 * O(1) per tick. Independent of rendering/SDL/VFS: the world is queried through
 * a small function-pointer interface so tests can use a fake map.
 *
 * Open choice recorded as D-040: the exact visibility metric is specified by
 * SA-13 (LOS) which is not yet available. Until then the leash falls back to a
 * Chebyshev tile radius (ARC_COOP_LEASH_RADIUS_TILES) and a tile viewport
 * (ARC_COOP_VIEW_*_TILES); supply arc_coop_world.visible to replace it with the
 * real LOS set without touching this module. See HANDOVER open items.
 */
#ifndef ARCPORT_COOP_H
#define ARCPORT_COOP_H

/* D-040 provisional defaults (replaced by SA-13 LOS via arc_coop_world.visible). */
#define ARC_COOP_LEASH_RADIUS_TILES 7
#define ARC_COOP_VIEW_W_TILES       15
#define ARC_COOP_VIEW_H_TILES       11
/* Safety bound for the regroup pull loop (not a per-tick cost). */
#define ARC_COOP_REGROUP_MAX_STEPS  4096

/* Largest map this module will operate on, in tiles. Chosen purely as an
 * int64_t overflow guard: with int map_w/map_h (each <= INT_MAX) a tile key is
 * (int64_t)y*map_w + x <= map_w*map_h, and the bounded planner scores squared
 * tile deltas ex*ex + ey*ey (~map_w^2 + map_h^2). Capping the tile count stops
 * both dimensions from being near INT_MAX at once, so every such product and
 * sum stays well inside int64_t (worst-case score < ~5e18 << INT64_MAX). 2^60
 * tiles is astronomically larger than any real map (Arcanum's are thousands of
 * tiles a side) yet leaves a comfortable margin. A map with a non-positive
 * dimension, or above this cap, is rejected (arc_coop_map_valid) and treated as
 * empty: no tile is in bounds, so the leash sim safely no-ops. */
#define ARC_COOP_MAP_MAX_TILES  (1LL << 60)

/* World-query interface. ctx is opaque; map size is in tiles.
 * walkable: 1 if the tile can be stood on (NULL => every in-bounds tile walkable).
 * visible : 1 if tile (tx,ty) is within the viewer-at-(cx,cy) visibility set
 *           (SA-13 LOS). NULL => Chebyshev radius fallback (D-040). */
typedef struct {
    void *ctx;
    int (*walkable)(void *ctx, int x, int y);
    int (*visible)(void *ctx, int cx, int cy, int tx, int ty);
    int map_w, map_h;
} arc_coop_world;

typedef struct {
    int leash_radius_tiles;
    int view_w_tiles, view_h_tiles;
} arc_coop_cfg;

typedef enum {
    ARC_COOP_SPECTATE = 0,   /* no slot assigned: P2 spectates, no leash */
    ARC_COOP_REGROUP  = 1,   /* slot assigned but companion out of range: catching up */
    ARC_COOP_CONTROLLED = 2  /* companion in range and under P2 control: leash active */
} arc_coop_p2_state;

typedef enum { ARC_MODE_REALTIME = 0, ARC_MODE_TURNBASED = 1 } arc_coop_mode;
typedef enum { ARC_TURN_P1 = 0, ARC_TURN_P2 = 1 } arc_coop_turn;

/* Camera rect in tiles (top-left + size), centred on P1 and clamped to map. */
typedef struct { int x, y, w, h; } arc_coop_cam;

/* One logic-tick movement intent; dx,dy each clamped to [-1,1] (8-dir). */
typedef struct { int dx, dy; } arc_coop_move;

typedef struct {
    arc_coop_cfg cfg;
    int p1x, p1y;                /* P1 (the PC) tile position */
    int p2x, p2y;                /* P2's controlled companion tile position */
    arc_coop_p2_state p2;
    int slot;                    /* companion slot P2 controls, -1 = none */
    arc_coop_mode mode;
    arc_coop_turn turn;          /* active turn owner (turn-based only) */
    int paused;                  /* global break/pause (either player) */
    int cam_x, cam_y;            /* camera top-left in tiles (clamped) */
    int unreachable;             /* companion has no valid follow path (hint) */
    unsigned long long tick;     /* logic tick counter */
} arc_coop_state;

arc_coop_cfg arc_coop_cfg_default(void);

/* 1 if the world's map dimensions are usable: map_w > 0, map_h > 0, and
 * map_w*map_h <= ARC_COOP_MAP_MAX_TILES so no tile-index or squared-distance
 * arithmetic in this module can overflow int64_t. An invalid (or NULL) world is
 * treated as having no walkable tiles, so the leash sim no-ops rather than
 * indexing an out-of-range or overflowing tile. */
int arc_coop_map_valid(const arc_coop_world *w);

/* Set up a single-player-shaped state (P2 spectating). cfg NULL => defaults. */
void arc_coop_init(arc_coop_state *s, const arc_coop_cfg *cfg, int p1x, int p1y);

/* P2 joins at runtime controlling slot at (p2x,p2y). In range => CONTROLLED,
 * out of range => REGROUP (catches up over subsequent ticks, never through
 * walls). May be called with the companion far away. */
void arc_coop_join(arc_coop_state *s, int slot, int p2x, int p2y,
                   const arc_coop_world *w);

/* P2 leaves co-op entirely => spectate, slot released. */
void arc_coop_leave(arc_coop_state *s);

/* P1 "wait here": releases the slot (companion reverts to NPC follower) so the
 * leash can never soft-lock P1. */
void arc_coop_wait_here(arc_coop_state *s);

/* P1 regroup: pull the party, stepping the companion toward P1 on valid tiles
 * until it is back in visibility (or no path exists => unreachable hint). */
void arc_coop_regroup(arc_coop_state *s, const arc_coop_world *w);

/* Global break (either player). real-time => pause; resume with paused=0. */
void arc_coop_set_break(arc_coop_state *s, int paused);

/* Switch real-time / turn-based. Entering real-time resets the turn to P1. */
void arc_coop_set_mode(arc_coop_state *s, arc_coop_mode m);

/* Turn-based: the active owner ends its turn, handing to the other. No-op in RT. */
void arc_coop_end_turn(arc_coop_state *s);

/* Map transition: the whole party is relocated together as the original does
 * (direct placement, no pathing). */
void arc_coop_transition(arc_coop_state *s, int p1x, int p1y, int p2x, int p2y,
                         const arc_coop_world *w);

/* Advance one logic tick with P1 and P2 movement intents. */
void arc_coop_tick(arc_coop_state *s, arc_coop_move p1, arc_coop_move p2,
                   const arc_coop_world *w);

/* Is (x,y) within P1's current visibility? */
int arc_coop_in_visibility(const arc_coop_state *s, int x, int y,
                           const arc_coop_world *w);

/* Every-tick invariant: when CONTROLLED, the companion is inside P1 visibility. */
int arc_coop_invariant_ok(const arc_coop_state *s, const arc_coop_world *w);

/* Current camera rect (tiles), centred on P1 and clamped to map edges. */
arc_coop_cam arc_coop_camera(const arc_coop_state *s, const arc_coop_world *w);

/* Deterministic bounded path planner (finding 2). Returns 1 if a walkable step
 * toward (tx,ty) was found and writes the resulting destination tile into
 * (*ox, *oy). Returns 0 if blocked, at target, or target unreachable. */
int arc_coop_plan_step(const arc_coop_world *w, int fromx, int fromy,
                       int tx, int ty, int *ox, int *oy);

/* Deterministic trace hash of the integer state (FNV-1a). Same script =>
 * identical trace (D-025/D-026). */
unsigned long long arc_coop_hash(const arc_coop_state *s);

#endif
