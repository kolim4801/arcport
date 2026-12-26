/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Bounded integer A* over the tile-walkability grid (B-107, follow-up to
 * B-106 / D-125).
 *
 * Design constraints (mirroring walkgrid: integer-only, deterministic,
 * zero heap on queries):
 *   - Fixed-capacity node pool + fixed-capacity binary min-heap open list,
 *     both inside the caller-owned arc_astar_ctx (declare it static/global;
 *     ~48 KiB). arc_astar_init is called once, arc_astar_find never allocates.
 *   - 8-directional movement with the same no-corner-cut rule as the leash
 *     planner (a diagonal step additionally requires BOTH orthogonal
 *     neighbour tiles walkable, src/coop/coop.c step_walkable).
 *   - Integer costs only: 10 per cardinal step, 14 per diagonal; the
 *     heuristic is the admissible integer octile bound 14*min + 10*(max-min)
 *     (never overestimates, so the popped-goal path is optimal).
 *   - Bounded failure: if the node pool or open list is exhausted before the
 *     goal is reached the query returns ARC_ASTAR_EBUDGET (a path may exist
 *     beyond the budget — this is NOT a no-path proof). ENOPATH is returned
 *     only when the search space was fully explored without reaching the
 *     goal.
 *
 * The result path excludes the start tile and includes the goal tile, in
 * step order. Determinism: fixed expansion order plus a total heap order
 * (f, then h, then node index) make repeated queries byte-identical.
 */
#ifndef ARCPORT_MAP_ASTAR_H
#define ARCPORT_MAP_ASTAR_H

#include <stdint.h>

#include "map/walkgrid.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ARC_ASTAR_MAX_NODES 1024  /* node pool + open list capacity        */
#define ARC_ASTAR_HASH      2048  /* power of two, > MAX_NODES (load<=0.5) */

typedef enum {
    ARC_ASTAR_OK = 0,     /* path found and written                       */
    ARC_ASTAR_EINVAL = -1,/* NULL args or empty path cap                  */
    ARC_ASTAR_ESTART = 1, /* start tile not walkable (or out of grid)     */
    ARC_ASTAR_EGOAL = 2,  /* goal tile not walkable (or out of grid)      */
    ARC_ASTAR_ENOPATH = 3,/* search space exhausted, no path exists       */
    ARC_ASTAR_EBUDGET = 4 /* node/open budget exhausted before the goal
                             (bounded failure; a path may exist)          */
} arc_astar_result;

typedef struct {
    int32_t x, y;         /* grid-local tile                              */
    int32_t g;            /* exact cost from the start (10/14 weights)    */
    int32_t h;            /* octile lower bound to the goal               */
    int32_t parent;       /* node index of the tree parent, -1 = start    */
    uint8_t closed;       /* popped and expanded                          */
} arc_astar_node;

typedef struct {
    arc_astar_node nodes[ARC_ASTAR_MAX_NODES];
    struct { int32_t g; int32_t idx; } open[ARC_ASTAR_MAX_NODES];
    int32_t  hash[ARC_ASTAR_HASH];     /* node index + 1                  */
    uint32_t hash_gen[ARC_ASTAR_HASH]; /* slot is live when equal to gen  */
    uint32_t gen;
    uint32_t n_nodes;
    int      n_open;
    /* Per-query stats (reset by arc_astar_find). */
    uint32_t expanded;                 /* nodes popped and closed          */
    uint32_t pushed;                   /* open list pushes incl. re-pushes */
} arc_astar_ctx;

/* One-time initialisation of the static pools (no allocation anywhere). */
void arc_astar_init(arc_astar_ctx *c);

/* Bounded integer A* from (sx,sy) to (tx,ty), both grid-local, over `g`.
 * On ARC_ASTAR_OK the path (goal included, start excluded) is written to
 * path_x/path_y (capacity `cap`) and *path_len is set; otherwise the output
 * arrays are left untouched and *path_len is set to 0. */
int arc_astar_find(arc_astar_ctx *c, const arc_walk_grid *g,
                   int sx, int sy, int tx, int ty,
                   int32_t *path_x, int32_t *path_y, int cap, int *path_len);

#ifdef __cplusplus
}
#endif

#endif /* ARCPORT_MAP_ASTAR_H */
