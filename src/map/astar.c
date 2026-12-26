/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "map/astar.h"

#include <string.h>

/* Integer movement costs (x1; no floating point anywhere). */
#define ARC_ASTAR_COST_CARDINAL 10
#define ARC_ASTAR_COST_DIAGONAL 14

/* Fixed expansion order: diagonals first like the leash planner's table. */
static const signed char ARC_ASTAR_DIR[8][2] = {
    { -1, -1 }, { 1, -1 }, { -1, 1 }, { 1, 1 },
    { 0, -1 }, { 0, 1 }, { -1, 0 }, { 1, 0 }
};

void arc_astar_init(arc_astar_ctx *c)
{
    if (!c) return;
    memset(c, 0, sizeof *c);
}

/* Admissible integer octile lower bound for 10/14 costs. */
static int32_t astar_octile(int dx, int dy)
{
    if (dx < 0) dx = -dx;
    if (dy < 0) dy = -dy;
    int mx = dx > dy ? dx : dy;
    int mn = dx > dy ? dy : dx;
    return ARC_ASTAR_COST_DIAGONAL * (int32_t)mn +
           ARC_ASTAR_COST_CARDINAL * (int32_t)(mx - mn);
}

/* ---- open-addressing hash over expanded tiles (key = y*w + x) ---------- */

static uint32_t astar_hash_slot(const arc_walk_grid *g, int x, int y)
{
    uint64_t key = (uint64_t)(int64_t)y * (uint64_t)g->w + (uint64_t)x;
    key *= 0x9E3779B97F4A7C15ull;             /* Fibonacci mixing          */
    return (uint32_t)((key >> 40) & (ARC_ASTAR_HASH - 1));
}

/* Node index of (x,y) in the pool, or -1 when not present. */
static int32_t astar_hash_get(const arc_astar_ctx *c, const arc_walk_grid *g,
                              int x, int y)
{
    uint32_t s = astar_hash_slot(g, x, y);
    for (;;) {
        if (c->hash_gen[s] != c->gen) return -1;
        int32_t e = c->hash[s];
        const arc_astar_node *n = &c->nodes[e - 1];
        if (n->x == x && n->y == y) return e - 1;
        s = (s + 1) & (ARC_ASTAR_HASH - 1);
    }
}

/* Insert node index for (x,y); caller guarantees the key is absent. */
static void astar_hash_put(arc_astar_ctx *c, const arc_walk_grid *g,
                           int32_t idx)
{
    const arc_astar_node *n = &c->nodes[idx];
    uint32_t s = astar_hash_slot(g, n->x, n->y);
    while (c->hash_gen[s] == c->gen) s = (s + 1) & (ARC_ASTAR_HASH - 1);
    c->hash_gen[s] = c->gen;
    c->hash[s] = idx + 1;
}

/* ---- fixed-capacity binary min-heap over (g + node.h, node.h, index) --- */

/* Total order on open entries by snapshot key: f = g + node.h, then h
 * (prefer the entry closer to the goal), then node index (insertion order).
 * Deterministic and stable across runs. */
static int astar_heap_less(const arc_astar_ctx *c,
                           int32_t ga, int32_t ia, int32_t gb, int32_t ib)
{
    int32_t fa = ga + c->nodes[ia].h;
    int32_t fb = gb + c->nodes[ib].h;
    if (fa != fb) return fa < fb;
    int32_t ha = c->nodes[ia].h, hb = c->nodes[ib].h;
    if (ha != hb) return ha < hb;
    return ia < ib;
}

static void astar_heap_swap(arc_astar_ctx *c, int i, int j)
{
    int32_t tg = c->open[i].g, ti = c->open[i].idx;
    c->open[i].g = c->open[j].g; c->open[i].idx = c->open[j].idx;
    c->open[j].g = tg; c->open[j].idx = ti;
}

static void astar_heap_push(arc_astar_ctx *c, int32_t g, int32_t idx)
{
    if (c->n_open >= ARC_ASTAR_MAX_NODES) return;           /* bounded    */
    int i = c->n_open++;
    c->open[i].g = g;
    c->open[i].idx = idx;
    while (i > 0) {
        int parent = (i - 1) / 2;
        if (!astar_heap_less(c, c->open[i].g, c->open[i].idx,
                                c->open[parent].g, c->open[parent].idx)) {
            break;
        }
        astar_heap_swap(c, i, parent);
        i = parent;
    }
    c->pushed++;
}

/* Pop the min entry into out_g/out_idx; caller checks n_open > 0. */
static void astar_heap_pop(arc_astar_ctx *c, int32_t *out_g, int32_t *out_idx)
{
    *out_g = c->open[0].g;
    *out_idx = c->open[0].idx;
    int last = --c->n_open;
    c->open[0].g = c->open[last].g;
    c->open[0].idx = c->open[last].idx;
    int i = 0;
    for (;;) {
        int l = 2 * i + 1, r = l + 1, m = i;
        if (l < c->n_open &&
            astar_heap_less(c, c->open[l].g, c->open[l].idx,
                               c->open[m].g, c->open[m].idx)) {
            m = l;
        }
        if (r < c->n_open &&
            astar_heap_less(c, c->open[r].g, c->open[r].idx,
                               c->open[m].g, c->open[m].idx)) {
            m = r;
        }
        if (m == i) break;
        astar_heap_swap(c, i, m);
        i = m;
    }
}

int arc_astar_find(arc_astar_ctx *c, const arc_walk_grid *g,
                   int sx, int sy, int tx, int ty,
                   int32_t *path_x, int32_t *path_y, int cap, int *path_len)
{
    int budget_hit = 0;

    if (path_len) { *path_len = 0; }
    if (!c || !g || !g->words || cap <= 0 || !path_x || !path_y || !path_len) {
        return ARC_ASTAR_EINVAL;
    }
    if (!arc_walk_grid_walkable(g, sx, sy)) return ARC_ASTAR_ESTART;
    if (!arc_walk_grid_walkable(g, tx, ty)) return ARC_ASTAR_EGOAL;
    if (sx == tx && sy == ty) return ARC_ASTAR_OK;   /* empty path          */

    c->gen++;
    if (c->gen == 0u) {
        memset(c->hash_gen, 0, sizeof c->hash_gen);
        c->gen = 1u;
    }
    c->n_nodes = 1;
    c->n_open = 0;
    c->expanded = 0;
    c->pushed = 0;

    c->nodes[0].x = (int32_t)sx;
    c->nodes[0].y = (int32_t)sy;
    c->nodes[0].g = 0;
    c->nodes[0].h = astar_octile(tx - sx, ty - sy);
    c->nodes[0].parent = -1;
    c->nodes[0].closed = 0;
    astar_hash_put(c, g, 0);
    astar_heap_push(c, 0, 0);

    for (;;) {
        if (c->n_open == 0) {
            return budget_hit ? ARC_ASTAR_EBUDGET : ARC_ASTAR_ENOPATH;
        }
        int32_t eg, ei;
        astar_heap_pop(c, &eg, &ei);
        arc_astar_node *cur = &c->nodes[ei];
        if (cur->closed) continue;                  /* stale duplicate      */
        if (cur->g != eg) continue;                 /* improved copy exists */
        cur->closed = 1;
        c->expanded++;

        if (cur->x == tx && cur->y == ty) {
            /* Reconstruct start->goal through the parent chain into the
             * caller array (reversed walk, then in-place reverse; the heap
             * is empty-reused as the index scratch stack). */
            int n = 0;
            for (int32_t i = ei; i >= 0; i = c->nodes[i].parent) {
                c->open[n].idx = i;
                n++;
            }
            if (n - 1 > cap) return ARC_ASTAR_EBUDGET; /* bounded (cannot
                                                  happen with cap >= pool) */
            for (int i = 0; i < n - 1; i++) {
                path_x[i] = c->nodes[c->open[n - 2 - i].idx].x;
                path_y[i] = c->nodes[c->open[n - 2 - i].idx].y;
            }
            *path_len = n - 1;
            return ARC_ASTAR_OK;
        }

        for (int d = 0; d < 8; d++) {
            int dx = ARC_ASTAR_DIR[d][0], dy = ARC_ASTAR_DIR[d][1];
            int nx = cur->x + dx, ny = cur->y + dy;
            if (!arc_walk_grid_walkable(g, nx, ny)) continue;
            if (dx != 0 && dy != 0 &&
                (!arc_walk_grid_walkable(g, cur->x + dx, cur->y) ||
                 !arc_walk_grid_walkable(g, cur->x, cur->y + dy))) {
                continue;                            /* no corner cutting   */
            }
            int32_t ng = cur->g + (dx != 0 && dy != 0
                                       ? ARC_ASTAR_COST_DIAGONAL
                                       : ARC_ASTAR_COST_CARDINAL);
            int32_t exist = astar_hash_get(c, g, nx, ny);
            if (exist >= 0) {
                arc_astar_node *en = &c->nodes[exist];
                if (en->closed || en->g <= ng) continue;
                en->g = ng;                          /* decrease-key via    */
                en->parent = ei;                     /* re-push             */
                astar_heap_push(c, ng, exist);
            } else {
                if (c->n_nodes >= ARC_ASTAR_MAX_NODES ||
                    c->n_open >= ARC_ASTAR_MAX_NODES) {
                    budget_hit = 1;                  /* keep draining open  */
                    continue;
                }
                arc_astar_node *nn = &c->nodes[c->n_nodes];
                nn->x = (int32_t)nx;
                nn->y = (int32_t)ny;
                nn->g = ng;
                nn->h = astar_octile(tx - nx, ty - ny);
                nn->parent = ei;
                nn->closed = 0;
                astar_hash_put(c, g, (int32_t)c->n_nodes);
                astar_heap_push(c, ng, (int32_t)c->n_nodes);
                c->n_nodes++;
            }
        }
    }
}
