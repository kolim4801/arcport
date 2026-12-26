/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Bounded integer A* unit tests (B-107). All grids are synthetic in-memory
 * bitsets (blocked bits set directly in the documented row-major words —
 * no game data, LEGAL §3). Covers:
 *   - straight-line sanity: cardinal / diagonal / mixed optimal lengths;
 *   - wall detour: routes through the only gap, never enters blocked tiles;
 *   - unreachable goal (walled-off region) -> ARC_ASTAR_ENOPATH;
 *   - node-budget exhaustion (comb maze) -> ARC_ASTAR_EBUDGET, deterministic;
 *   - start/goal blocked or out of grid -> ESTART/EGOAL, same tile -> len 0;
 *   - no-corner-cut: a diagonal whose orthogonal neighbours are blocked is
 *     never taken;
 *   - determinism: repeated identical queries give byte-identical paths. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "map/walkgrid.h"
#include "map/astar.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* Large pools: keep them out of the stack. */
static arc_astar_ctx  C;
static arc_walk_grid  G;
static int32_t PX[ARC_ASTAR_MAX_NODES], PY[ARC_ASTAR_MAX_NODES];
static int32_t QX[ARC_ASTAR_MAX_NODES], QY[ARC_ASTAR_MAX_NODES];

static void grid_open(uint32_t w, uint32_t h)
{
    /* free, not clear: re-init must not leak the previous words array (LSan) */
    arc_walk_grid_free(&G);
    EXPECT(arc_walk_grid_init(&G, w, h) == 0);
}

static void blk(int x, int y)
{
    uint32_t i = (uint32_t)y * G.w + (uint32_t)x;
    if ((G.words[i >> 5] >> (i & 31u) & 1u) == 0) {
        G.words[i >> 5] |= 1u << (i & 31u);
        G.blocked_tiles++;
    }
}

/* Structural validity: contiguous Chebyshev-1 steps from just-after start to
 * goal, never entering a blocked tile, never cutting a diagonal corner. */
static int path_valid(int sx, int sy, int tx, int ty,
                      const int32_t *px, const int32_t *py, int len)
{
    int cx = sx, cy = sy;
    for (int i = 0; i < len; i++) {
        int dx = px[i] - cx, dy = py[i] - cy;
        if (dx < -1 || dx > 1 || dy < -1 || dy > 1 || (dx == 0 && dy == 0)) {
            return 0;
        }
        if (dx != 0 && dy != 0 &&
            (!arc_walk_grid_walkable(&G, cx + dx, cy) ||
             !arc_walk_grid_walkable(&G, cx, cy + dy))) {
            return 0;                       /* corner cut */
        }
        cx = px[i]; cy = py[i];
        if (!arc_walk_grid_walkable(&G, cx, cy)) return 0;
    }
    return cx == tx && cy == ty;
}

static void t_straight_lines(void)
{
    int len = -1;
    arc_astar_init(&C);

    grid_open(64, 64);
    EXPECT(arc_astar_find(&C, &G, 5, 5, 15, 5, PX, PY, ARC_ASTAR_MAX_NODES, &len) == ARC_ASTAR_OK);
    EXPECT(len == 10);                       /* pure cardinal             */
    EXPECT(path_valid(5, 5, 15, 5, PX, PY, len));

    EXPECT(arc_astar_find(&C, &G, 5, 5, 15, 15, PX, PY, ARC_ASTAR_MAX_NODES, &len) == ARC_ASTAR_OK);
    EXPECT(len == 10);                       /* pure diagonal             */
    EXPECT(path_valid(5, 5, 15, 15, PX, PY, len));

    EXPECT(arc_astar_find(&C, &G, 0, 0, 7, 3, PX, PY, ARC_ASTAR_MAX_NODES, &len) == ARC_ASTAR_OK);
    EXPECT(len == 7);                        /* octile optimum            */
    EXPECT(path_valid(0, 0, 7, 3, PX, PY, len));

    /* Cost check on the mixed line: 3 diagonals + 4 cardinals = 82. */
    EXPECT(arc_astar_find(&C, &G, 0, 0, 7, 3, PX, PY, ARC_ASTAR_MAX_NODES, &len) == ARC_ASTAR_OK);
    {
        int32_t cost = 0, cx = 0, cy = 0;
        for (int i = 0; i < len; i++) {
            int dx = PX[i] - cx, dy = PY[i] - cy;
            cost += (dx != 0 && dy != 0) ? 14 : 10;
            cx = PX[i]; cy = PY[i];
        }
        EXPECT(cost == 82);
    }
}

static void t_wall_detour(void)
{
    int len = -1;
    grid_open(32, 32);
    for (int y = 0; y < 32; y++) {
        if (y != 30) blk(16, y);             /* wall with a single gap    */
    }
    int rc = arc_astar_find(&C, &G, 8, 8, 24, 8, PX, PY, ARC_ASTAR_MAX_NODES, &len);
    EXPECT(rc == ARC_ASTAR_OK);
    EXPECT(len > 16);                        /* detour, not a straight line */
    EXPECT(path_valid(8, 8, 24, 8, PX, PY, len));
    EXPECT(PX[len - 1] == 24 && PY[len - 1] == 8);
    /* Optimal with the no-corner-cut rule: the single-tile gap (16,30) can
     * only be entered and left cardinally (its diagonal neighbours along
     * the wall fail the corner rule), so each side needs 7 diagonals + 15
     * verticals + 1 horizontal = 23 steps -> 46 total. */
    EXPECT(len == 46);
}

static void t_unreachable(void)
{
    int len = -1;
    grid_open(24, 24);
    /* Closed ring around the walkable goal (8,8): x in [6,10], y in [6,10]. */
    for (int x = 6; x <= 10; x++) { blk(x, 6); blk(x, 10); }
    for (int y = 6; y <= 10; y++) { blk(6, y); blk(10, y); }
    EXPECT(arc_astar_find(&C, &G, 2, 2, 8, 8, PX, PY, ARC_ASTAR_MAX_NODES, &len)
           == ARC_ASTAR_ENOPATH);
    EXPECT(len == 0);
}

static void t_budget(void)
{
    int len = -1;
    /* Comb maze: vertical walls every 6 columns, one gap alternating at the
     * top/bottom edge -> the only path zigzags the full height per wall;
     * far more than ARC_ASTAR_MAX_NODES nodes are reachable, so the bounded
     * search must report EBUDGET (not ENOPATH) before proving anything. */
    grid_open(64, 64);
    for (int wx = 5; wx < 64; wx += 6) {
        for (int y = 0; y < 64; y++) {
            int gap = ((wx / 6) & 1) ? 1 : 62;
            if (y != gap) blk(wx, y);
        }
    }
    int rc = arc_astar_find(&C, &G, 1, 32, 63, 32, PX, PY, ARC_ASTAR_MAX_NODES, &len);
    EXPECT(rc == ARC_ASTAR_EBUDGET);
    EXPECT(len == 0);
    /* Deterministic bounded failure on repetition. */
    EXPECT(arc_astar_find(&C, &G, 1, 32, 63, 32, QX, QY, ARC_ASTAR_MAX_NODES, &len)
           == ARC_ASTAR_EBUDGET);
}

static void t_arg_errors(void)
{
    int len = -1;
    grid_open(16, 16);
    blk(4, 4);
    blk(10, 10);
    EXPECT(arc_astar_find(&C, &G, 4, 4, 8, 8, PX, PY, ARC_ASTAR_MAX_NODES, &len)
           == ARC_ASTAR_ESTART);
    EXPECT(arc_astar_find(&C, &G, 2, 2, 10, 10, PX, PY, ARC_ASTAR_MAX_NODES, &len)
           == ARC_ASTAR_EGOAL);
    EXPECT(arc_astar_find(&C, &G, 2, 2, 99, 3, PX, PY, ARC_ASTAR_MAX_NODES, &len)
           == ARC_ASTAR_EGOAL);              /* out-of-grid goal          */
    EXPECT(arc_astar_find(&C, &G, 2, 2, 2, 2, PX, PY, ARC_ASTAR_MAX_NODES, &len)
           == ARC_ASTAR_OK);
    EXPECT(len == 0);
    EXPECT(arc_astar_find(NULL, &G, 0, 0, 1, 1, PX, PY, ARC_ASTAR_MAX_NODES, &len)
           == ARC_ASTAR_EINVAL);
    EXPECT(arc_astar_find(&C, &G, 0, 0, 1, 1, PX, PY, 0, &len)
           == ARC_ASTAR_EINVAL);
}

static void t_no_corner_cut(void)
{
    int len = -1;
    grid_open(8, 8);
    blk(3, 2);
    blk(2, 3);                               /* blocks the direct diagonal */
    int rc = arc_astar_find(&C, &G, 2, 2, 3, 3, PX, PY, ARC_ASTAR_MAX_NODES, &len);
    EXPECT(rc == ARC_ASTAR_OK);
    EXPECT(len >= 3);                        /* 1-step diagonal impossible */
    EXPECT(path_valid(2, 2, 3, 3, PX, PY, len));
}

static void t_determinism(void)
{
    int l1 = -1, l2 = -1;
    grid_open(48, 48);
    for (int i = 0; i < 20; i++) {           /* pseudo-random (fixed) scatter */
        blk((i * 7) % 48, (i * 11) % 48);
    }
    blk(40, 40);                             /* keep the goal clear: pick another */
    int rc1 = arc_astar_find(&C, &G, 2, 2, 40, 41, PX, PY, ARC_ASTAR_MAX_NODES, &l1);
    int rc2 = arc_astar_find(&C, &G, 2, 2, 40, 41, QX, QY, ARC_ASTAR_MAX_NODES, &l2);
    EXPECT(rc1 == rc2);
    EXPECT(rc1 == ARC_ASTAR_OK);
    EXPECT(l1 == l2);
    EXPECT(l1 > 0 && (size_t)l1 <= sizeof PX / sizeof PX[0]);
    if (rc1 == ARC_ASTAR_OK && l1 == l2 && l1 > 0) {
        EXPECT(memcmp(PX, QX, (size_t)l1 * sizeof *PX) == 0);
        EXPECT(memcmp(PY, QY, (size_t)l1 * sizeof *PY) == 0);
    }
    EXPECT(path_valid(2, 2, 40, 41, PX, PY, l1));
}

int main(void)
{
    t_straight_lines();
    t_wall_detour();
    t_unreachable();
    t_budget();
    t_arg_errors();
    t_no_corner_cut();
    t_determinism();
    arc_walk_grid_free(&G);
    if (fails == 0) { printf("astar: all OK\n"); return 0; }
    printf("astar: %d FAILURES\n", fails);
    return 1;
}
