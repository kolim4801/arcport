/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "scene/realmap_ctl.h"
#include <string.h>

void arc_realmap_ctl_init(arc_realmap_ctl *ctl, arc_scene *scene, int coop,
                          int center_tx, int center_ty,
                          arc_realmap_set_center_fn set_center, void *center_ctx)
{
    if (!ctl) return;
    memset(ctl, 0, sizeof *ctl);
    ctl->scene = scene;
    ctl->coop = coop;
    ctl->p1_walk = coop ? 1 : 0;
    ctl->center_tx = center_tx;
    ctl->center_ty = center_ty;
    ctl->set_center = set_center;
    ctl->center_ctx = center_ctx;
}

void arc_realmap_ctl_set_p1_walk(arc_realmap_ctl *ctl, int enabled)
{
    if (!ctl) return;
    ctl->p1_walk = enabled ? 1 : 0;
    ctl->pan_px = 0;
    ctl->pan_py = 0;
    ctl->pan_vx_fp = 0;
    ctl->pan_vy_fp = 0;
    ctl->pan_scrolled_this_tick = 0;
    ctl->press_down = 0;
    ctl->dragging = 0;
}

void arc_realmap_ctl_set_astar(arc_realmap_ctl *ctl,
                               const arc_walk_grid *grid, int ox, int oy,
                               arc_astar_ctx *astar)
{
    if (!ctl) return;
    ctl->grid = grid;
    ctl->grid_ox = ox;
    ctl->grid_oy = oy;
    ctl->astar = astar;
    ctl->has_path = 0;
    ctl->path_len = 0;
    ctl->path_idx = 0;
    ctl->p2_has_path = 0;
    ctl->p2_path_len = 0;
    ctl->p2_path_idx = 0;
}

void arc_realmap_ctl_set_walk_migrate(arc_realmap_ctl *ctl,
                                      arc_realmap_walk_migrate_fn fn, void *ctx)
{
    if (!ctl) return;
    ctl->walk_migrate = fn;
    ctl->walk_migrate_ctx = ctx;
}

/* Plan a stamped A* path from the map-absolute tile (from_x, from_y) to the
 * map-absolute target (tx, ty) into the caller's waypoint arrays (P1 or the
 * P2 companion, B-107/B-112). Bounded failures (unreachable, budget, blocked
 * start/goal) leave *has_path = 0 so the legacy per-tick planner stays in
 * charge (B-105 behaviour, e.g. walking greedily toward a goal on a blocked
 * tile). arc_astar_find stores the STEPS only (path[0] = first step, the
 * start tile is not part of the array), so the plan start is remembered
 * alongside (start_x/start_y) for the follow-side position check. */
static void ctl_plan_path(arc_realmap_ctl *ctl, int from_x, int from_y,
                          int tx, int ty, int *has_path,
                          int32_t *px, int32_t *py, int *plen, int *pidx,
                          int *start_x, int *start_y)
{
    *has_path = 0;
    *plen = 0;
    *pidx = 0;
    if (!ctl->grid || !ctl->astar || !ctl->scene) return;

    int sx = from_x - ctl->grid_ox;
    int sy = from_y - ctl->grid_oy;
    int gx = tx - ctl->grid_ox;
    int gy = ty - ctl->grid_oy;
    if (sx < 0 || sy < 0 || gx < 0 || gy < 0 ||
        (uint32_t)sx >= ctl->grid->w || (uint32_t)sy >= ctl->grid->h ||
        (uint32_t)gx >= ctl->grid->w || (uint32_t)gy >= ctl->grid->h) {
        return;                                 /* outside the window      */
    }
    int rc = arc_astar_find(ctl->astar, ctl->grid, sx, sy, gx, gy,
                            px, py, ARC_ASTAR_MAX_NODES, plen);
    if (rc == ARC_ASTAR_OK && *plen > 0) {
        *has_path = 1;
        *pidx = 0;                              /* next waypoint = path[0] */
        *start_x = from_x;
        *start_y = from_y;
        ctl->stats.astar_ok++;
    } else if (rc != ARC_ASTAR_EINVAL) {
        ctl->stats.astar_fail++;
        *plen = 0;
    }
}

/* P1 A* plan from the PC tile (B-107). */
static void ctl_plan_astar(arc_realmap_ctl *ctl, int tx, int ty)
{
    ctl_plan_path(ctl, ctl->scene->coop.p1x, ctl->scene->coop.p1y,
                  tx, ty, &ctl->has_path,
                  ctl->path_x, ctl->path_y, &ctl->path_len, &ctl->path_idx,
                  &ctl->path_sx, &ctl->path_sy);
}

/* P2 companion A* plan from the companion tile (B-112). */
static void ctl_plan_p2_astar(arc_realmap_ctl *ctl, int tx, int ty)
{
    ctl_plan_path(ctl, ctl->scene->coop.p2x, ctl->scene->coop.p2y,
                  tx, ty, &ctl->p2_has_path,
                  ctl->p2_path_x, ctl->p2_path_y,
                  &ctl->p2_path_len, &ctl->p2_path_idx,
                  &ctl->p2_path_sx, &ctl->p2_path_sy);
}

/* Consume the next waypoint of a stamped path into `mv` (P1 or P2). Returns 1
 * when a step was set. The walker is expected on the plan start tile before
 * the first step (the A* array holds steps only, not the start) and on
 * path[pidx-1] afterwards; a mismatch (walker displaced) or a next tile that
 * is no longer walkable drops the path (not the target). */
static int ctl_follow_step(const arc_realmap_ctl *ctl, int cur_x, int cur_y,
                           const int32_t *px, const int32_t *py,
                           int plen, int pidx, int start_x, int start_y,
                           int *has_path, arc_coop_move *mv)
{
    if (pidx >= plen) {
        *has_path = 0;
        return 0;
    }
    int ex = (pidx == 0) ? start_x : px[pidx - 1] + ctl->grid_ox;
    int ey = (pidx == 0) ? start_y : py[pidx - 1] + ctl->grid_oy;
    int nx = px[pidx] + ctl->grid_ox;
    int ny = py[pidx] + ctl->grid_oy;
    if (cur_x != ex || cur_y != ey ||
        !arc_walk_grid_walkable(ctl->grid, px[pidx], py[pidx])) {
        *has_path = 0;
        return 0;
    }
    mv->dx = nx - cur_x;
    mv->dy = ny - cur_y;
    if (pidx + 1 >= plen) *has_path = 0;
    return 1;
}

/* P1 wrapper: advance the controller's own P1 waypoint cursor (B-107). */
static int ctl_follow_path(arc_realmap_ctl *ctl, int cur_x, int cur_y,
                           arc_coop_move *p1)
{
    if (!ctl->has_path) return 0;
    int ok = ctl_follow_step(ctl, cur_x, cur_y,
                             ctl->path_x, ctl->path_y,
                             ctl->path_len, ctl->path_idx,
                             ctl->path_sx, ctl->path_sy,
                             &ctl->has_path, p1);
    if (ok) {
        ctl->path_idx++;
        if (ctl->path_idx >= ctl->path_len) ctl->has_path = 0;
    }
    return ok;
}

/* P2 wrapper: advance the companion waypoint cursor (B-112). */
static int ctl_follow_p2_path(arc_realmap_ctl *ctl, int cur_x, int cur_y,
                              arc_coop_move *p2)
{
    if (!ctl->p2_has_path) return 0;
    int ok = ctl_follow_step(ctl, cur_x, cur_y,
                             ctl->p2_path_x, ctl->p2_path_y,
                             ctl->p2_path_len, ctl->p2_path_idx,
                             ctl->p2_path_sx, ctl->p2_path_sy,
                             &ctl->p2_has_path, p2);
    if (ok) {
        ctl->p2_path_idx++;
        if (ctl->p2_path_idx >= ctl->p2_path_len) ctl->p2_has_path = 0;
    }
    return ok;
}

/* Legacy per-tick greedy planner (B-105): bounded BFS step toward the target
 * through the scene's walkable provider (needs the sector preloaded). Shared
 * by P1 and the P2 companion (B-112); on failure the walker's target is
 * cleared and its blocked counter bumped. */
static void ctl_plan_legacy(arc_realmap_ctl *ctl, int cur_x, int cur_y,
                            int tx, int ty, arc_coop_move *mv,
                            int *has_target, uint64_t *blocked)
{
    arc_scene_preload_camera(ctl->scene);
    arc_coop_world w = arc_scene_coop_world(ctl->scene);
    int nx = cur_x, ny = cur_y;
    int planned = arc_coop_plan_step(&w, cur_x, cur_y, tx, ty, &nx, &ny);
    if (planned && (nx != cur_x || ny != cur_y)) {
        mv->dx = nx - cur_x;
        mv->dy = ny - cur_y;
    } else {
        (*blocked)++;
        *has_target = 0;
        mv->dx = 0; mv->dy = 0;
    }
}

/* B-110 wall-slide: a direct move intent (pad stick/dpad or keyboard) whose
 * exact diagonal tile is blocked in the walk grid is deflected onto its
 * walkable axis component so the player glides along a wall instead of
 * stalling on every blocked diagonal. The full step stays preferred; a
 * straight (single-axis) intent is never rotated into an unpressed direction;
 * a start outside the stamped window, a missing grid or a fully boxed-in
 * player keeps the raw B-105 intent (the scene walkable provider stays the
 * movement authority, so the blocked-step stat still fires). Deterministic
 * axis order: the dominant component first (|dx| >= |dy| -> (dx,0) then
 * (0,dy), else mirrored; ties try x first). Out-of-grid blocked() reads 0, so
 * candidates beyond the window edge pass through to the scene unchecked. */
static arc_coop_move ctl_slide(const arc_realmap_ctl *ctl, int from_x, int from_y,
                               arc_coop_move m, int *slid)
{
    arc_coop_move r = m;
    *slid = 0;
    if (!ctl->grid || (m.dx == 0 || m.dy == 0)) return r;

    int x0 = from_x - ctl->grid_ox;
    int y0 = from_y - ctl->grid_oy;
    if (x0 < 0 || y0 < 0 ||
        (uint32_t)x0 >= ctl->grid->w || (uint32_t)y0 >= ctl->grid->h) {
        return r;
    }
    if (!arc_walk_grid_blocked(ctl->grid, x0 + m.dx, y0 + m.dy)) return r;

    arc_coop_move ax = { m.dx, 0 };
    arc_coop_move ay = { 0, m.dy };
    int adx = m.dx < 0 ? -m.dx : m.dx;
    int ady = m.dy < 0 ? -m.dy : m.dy;
    const arc_coop_move *first = adx >= ady ? &ax : &ay;
    const arc_coop_move *second = adx >= ady ? &ay : &ax;
    if (!arc_walk_grid_blocked(ctl->grid, x0 + first->dx, y0 + first->dy)) {
        *slid = 1;
        return *first;
    }
    if (!arc_walk_grid_blocked(ctl->grid, x0 + second->dx, y0 + second->dy)) {
        *slid = 1;
        return *second;
    }
    return r;
}

/* B-112 P2 companion target clamp (COUCH-COOP-PLAN rule 1: the companion's
 * movement target is clamped to visible+walkable tiles): a shift-held click
 * must land on a walkable tile inside the camera rect. A blocked or
 * out-of-window click snaps to the nearest walkable tile inside the camera
 * rect, found in deterministic Chebyshev rings (dy outer, dx inner) of radius
 * <= ARC_CTL_P2_SNAP around the click. Without a grid the raw tile passes
 * through; if visibility is enforced and no candidate exists, P2 stays put. */
#define ARC_CTL_P2_SNAP 8

static void ctl_clamp_p2_target(const arc_realmap_ctl *ctl, int tx, int ty,
                                int *out_x, int *out_y)
{
    *out_x = tx;
    *out_y = ty;
    if (!ctl->grid || !ctl->scene) return;

    arc_coop_cam cam = arc_scene_camera(ctl->scene);
    arc_coop_world w = arc_scene_coop_world(ctl->scene);
    int check_visibility = ctl->coop && ctl->scene->coop.p2 != ARC_COOP_SPECTATE &&
                           arc_coop_map_valid(&w);
    for (int r = 0; r <= ARC_CTL_P2_SNAP; r++) {
        for (int dy = -r; dy <= r; dy++) {
            for (int dx = -r; dx <= r; dx++) {
                if (dx != -r && dx != r && dy != -r && dy != r) continue;
                int wx = tx + dx, wy = ty + dy;
                int gx = wx - ctl->grid_ox, gy = wy - ctl->grid_oy;
                if (wx < cam.x || wy < cam.y ||
                    wx >= cam.x + cam.w || wy >= cam.y + cam.h) continue;
                if (gx < 0 || gy < 0 ||
                    (uint32_t)gx >= ctl->grid->w ||
                    (uint32_t)gy >= ctl->grid->h) continue;
                if (arc_walk_grid_walkable(ctl->grid, gx, gy) &&
                    (!check_visibility ||
                     arc_coop_in_visibility(&ctl->scene->coop, wx, wy, &w))) {
                    *out_x = wx;
                    *out_y = wy;
                    return;
                }
            }
        }
    }
    if (check_visibility) {
        *out_x = ctl->scene->coop.p2x;
        *out_y = ctl->scene->coop.p2y;
    }
}

static void clamp_center(arc_realmap_ctl *ctl){
    if (!ctl || !ctl->scene) return;
    int mw = ctl->scene->proj.map_w;
    int mh = ctl->scene->proj.map_h;
    if (mw > 0) {
        if (ctl->center_tx < 0) ctl->center_tx = 0;
        if (ctl->center_tx >= mw) ctl->center_tx = mw - 1;
    }
    if (mh > 0) {
        if (ctl->center_ty < 0) ctl->center_ty = 0;
        if (ctl->center_ty >= mh) ctl->center_ty = mh - 1;
    }
}

/* pan_px/py are added to the screen origin. The actual iso projection is
 * (ty-tx)*tw/2, (tx+ty)*th/2. Moving the centre by (+1,-1) therefore
 * shifts the world RIGHT by tw; (+1,+1) shifts it UP by th. Subtracting
 * those screen shifts from the remainder makes each fold pixel-exact. */
static void apply_pixel_pan(arc_realmap_ctl *ctl, int dx, int dy)
{
    int tw = 0, th = 0;
    arc_scene_proj_dims(&ctl->scene->proj, &tw, &th);
    /* Match the projection's integer half-dimensions for custom iso sizes. */
    if (ctl->scene->proj.iso_mode) {
        tw = (tw / 2) * 2;
        th = (th / 2) * 2;
    }
    if (tw <= 0 || th <= 0) return;

    int old_tx = ctl->center_tx, old_ty = ctl->center_ty;
    int64_t px = (int64_t)ctl->pan_px + dx;
    int64_t py = (int64_t)ctl->pan_py + dy;
    int fx = (int)(px / tw), fy = (int)(py / th);
    ctl->pan_px = (int32_t)(px % tw);
    ctl->pan_py = (int32_t)(py % th);

    if (ctl->scene->proj.iso_mode) {
        ctl->center_tx += fx - fy;
        ctl->center_ty -= fx + fy;
    } else {
        ctl->center_tx -= fx;
        ctl->center_ty -= fy;
    }
    int want_tx = ctl->center_tx, want_ty = ctl->center_ty;
    clamp_center(ctl);
    if (ctl->center_tx != want_tx || ctl->center_ty != want_ty) {
        ctl->pan_px = 0;
        ctl->pan_py = 0;
        ctl->pan_vx_fp = 0;
        ctl->pan_vy_fp = 0;
        ctl->pan_scrolled_this_tick = 0;
    }
    if (ctl->set_center &&
        (ctl->center_tx != old_tx || ctl->center_ty != old_ty)) {
        ctl->set_center(ctl->center_ctx, ctl->center_tx, ctl->center_ty);
    }
}

static void apply_drag_pan(arc_realmap_ctl *ctl, int cur_x, int cur_y)
{
    if (!ctl || !ctl->scene || ctl->coop || ctl->p1_walk) return;
    apply_pixel_pan(ctl, cur_x - ctl->drag_start_x, cur_y - ctl->drag_start_y);
    ctl->drag_start_x = cur_x;
    ctl->drag_start_y = cur_y;
}

static void apply_scroll_pan(arc_realmap_ctl *ctl, int dx, int dy)
{
    if (ctl->scroll_speed_px > 0 && ctl->scene) {
        int speed = ctl->scroll_speed_px;
        int tdx, tdy;
        if (ctl->scene->proj.iso_mode) {
            int tw = 0, th = 0;
            arc_scene_proj_dims(&ctl->scene->proj, &tw, &th);
            if (tw / 2 <= 0) return;
            /* Preserve the discrete tile-step direction: scroll (+1,0)
             * moves world pixels right/up, unlike a rightward drag. */
            tdx = (dx - dy) * speed;
            tdy = (int)((int64_t)-(dx + dy) * speed * (th / 2) / (tw / 2));
        } else {
            tdx = -dx * speed;
            tdy = -dy * speed;
        }
        if (!ctl->scroll_ease) {
            apply_pixel_pan(ctl, tdx, tdy);
            return;
        }

        int32_t tvx = tdx * 256, tvy = tdy * 256;
        ctl->pan_vx_fp += ((tvx - ctl->pan_vx_fp) * 3) / 8;
        ctl->pan_vy_fp += ((tvy - ctl->pan_vy_fp) * 3) / 8;
        int px = (ctl->pan_vx_fp >= 0 ? ctl->pan_vx_fp + 128 : ctl->pan_vx_fp - 128) / 256;
        int py = (ctl->pan_vy_fp >= 0 ? ctl->pan_vy_fp + 128 : ctl->pan_vy_fp - 128) / 256;
        ctl->pan_scrolled_this_tick = 1;
        if (px != 0 || py != 0) apply_pixel_pan(ctl, px, py);
        return;
    }
    ctl->pan_px = 0;
    ctl->pan_py = 0;
    ctl->center_tx += dx;
    ctl->center_ty += dy;
    clamp_center(ctl);
    if (ctl->set_center) {
        ctl->set_center(ctl->center_ctx, ctl->center_tx, ctl->center_ty);
    }
}

void arc_realmap_ctl_action(arc_realmap_ctl *ctl, const arc_action *a)
{
    if (!ctl || !a) return;

    switch (a->type) {
    case ARC_ACT_SCROLL:
        if (a->code != 0) {
            /* Ignore pad scroll actions: arc_coop_live is the single move source for pads */
            break;
        }
        if (!ctl->coop && !ctl->p1_walk) {
            ctl->stats.scrolls++;
            apply_scroll_pan(ctl, a->x, a->y);
        } else {
            /* In co-op or 1P walking, keyboard WASD/arrows route through mkb translator's scroll actions */
            int pl = ctl->coop ? a->player : ARC_P1;
            if (pl < ARC_PLAYER_COUNT) {
                ctl->kb_move[pl].dx += a->x;
                ctl->kb_move[pl].dy += a->y;
            }
        }
        break;

    case ARC_ACT_PRIMARY_DOWN:
        ctl->press_down = 1;
        ctl->drag_start_x = a->x;
        ctl->drag_start_y = a->y;
        break;

    case ARC_ACT_DRAG_BEGIN:
        ctl->stats.drags++;
        ctl->dragging = 1;
        if (!ctl->press_down) {
            ctl->drag_start_x = a->x;
            ctl->drag_start_y = a->y;
        }
        apply_drag_pan(ctl, a->x, a->y);
        break;

    case ARC_ACT_DRAG_MOVE:
        if (ctl->dragging) {
            apply_drag_pan(ctl, a->x, a->y);
        }
        break;

    case ARC_ACT_DRAG_END:
        ctl->press_down = 0;
        if (ctl->dragging) {
            apply_drag_pan(ctl, a->x, a->y);
            ctl->dragging = 0;
        }
        break;

    case ARC_ACT_PRIMARY_UP:
        ctl->press_down = 0;
        if (!ctl->dragging) {
            ctl->stats.clicks++;
            if (ctl->scene) {
                arc_coop_cam cam = arc_scene_camera(ctl->scene);
                arc_scene_proj proj = ctl->scene->proj;
                if (!ctl->coop && !ctl->p1_walk) {
                    proj.origin_x_px += ctl->pan_px;
                    proj.origin_y_px += ctl->pan_py;
                }
                int tx = -1, ty = -1;
                if (arc_scene_screen_to_tile(&proj, cam,
                                             a->x, a->y, &tx, &ty) == 0) {
                    if (ctl->coop && (a->code & ARC_PRIM_MOD_SHIFT)) {
                        /* B-112: shift-held click orders the P2 companion;
                         * the target is clamped to visible+walkable. */
                        int gx = tx, gy = ty;
                        ctl_clamp_p2_target(ctl, tx, ty, &gx, &gy);
                        ctl->p2_has_target = 1;
                        ctl->p2_target_tx = gx;
                        ctl->p2_target_ty = gy;
                        ctl_plan_p2_astar(ctl, gx, gy);
                        if (ctl->scene->coop.p2x == gx &&
                            ctl->scene->coop.p2y == gy) {
                            ctl->p2_has_target = 0;
                            ctl->p2_has_path = 0;
                        }
                    } else if (ctl->coop || ctl->p1_walk) {
                        ctl->has_target = 1;
                        ctl->target_tx = tx;
                        ctl->target_ty = ty;
                        ctl_plan_astar(ctl, tx, ty);
                        if (ctl->scene->coop.p1x == tx && ctl->scene->coop.p1y == ty) {
                            ctl->has_target = 0;
                            ctl->has_path = 0;
                        }
                    } else {
                        ctl->center_tx = tx;
                        ctl->center_ty = ty;
                        ctl->pan_px = 0;
                        ctl->pan_py = 0;
                        ctl->pan_vx_fp = 0;
                        ctl->pan_vy_fp = 0;
                        ctl->pan_scrolled_this_tick = 0;
                        if (ctl->set_center) {
                            ctl->set_center(ctl->center_ctx, tx, ty);
                        }
                    }
                }
            }
        }
        break;

    case ARC_ACT_SECONDARY_DOWN:
    case ARC_ACT_SECONDARY_UP:
        ctl->has_target = 0;
        ctl->has_path = 0;
        ctl->p2_has_target = 0;
        ctl->p2_has_path = 0;
        break;

    default:
        break;
    }
}

void arc_realmap_ctl_tick(arc_realmap_ctl *ctl, arc_coop_move pad_p1, arc_coop_move pad_p2)
{
    if (!ctl || !ctl->scene) return;

    if (!ctl->coop && !ctl->p1_walk) {
        if (pad_p1.dx != 0 || pad_p1.dy != 0) {
            ctl->stats.scrolls++;
            apply_scroll_pan(ctl, pad_p1.dx, pad_p1.dy);
        }
        if (ctl->scroll_speed_px > 0 && ctl->scroll_ease && !ctl->pan_scrolled_this_tick &&
            (ctl->pan_vx_fp != 0 || ctl->pan_vy_fp != 0)) {
            ctl->pan_vx_fp = (ctl->pan_vx_fp * 5) / 8;
            ctl->pan_vy_fp = (ctl->pan_vy_fp * 5) / 8;
            if (ctl->pan_vx_fp > -128 && ctl->pan_vx_fp < 128) ctl->pan_vx_fp = 0;
            if (ctl->pan_vy_fp > -128 && ctl->pan_vy_fp < 128) ctl->pan_vy_fp = 0;
            int px = (ctl->pan_vx_fp >= 0 ? ctl->pan_vx_fp + 128 : ctl->pan_vx_fp - 128) / 256;
            int py = (ctl->pan_vy_fp >= 0 ? ctl->pan_vy_fp + 128 : ctl->pan_vy_fp - 128) / 256;
            if (px != 0 || py != 0) apply_pixel_pan(ctl, px, py);
        }
        ctl->pan_scrolled_this_tick = 0;
        ctl->kb_move[ARC_P1].dx = 0; ctl->kb_move[ARC_P1].dy = 0;
        ctl->kb_move[ARC_P2].dx = 0; ctl->kb_move[ARC_P2].dy = 0;
        return;
    }

    ctl->pan_px = 0;
    ctl->pan_py = 0;

    /* P2 companion: full P2 control when co-op (`ctl->coop`) is active, or
     * AI follower steps (`pad_p2`) once recruited (`p2 != ARC_COOP_SPECTATE`). */
    arc_coop_move p2 = { 0, 0 };
    if (ctl->coop) {
        p2 = pad_p2;
        int p2_direct = (p2.dx != 0 || p2.dy != 0);
        if (!p2_direct) {
            p2 = ctl->kb_move[ARC_P2];
            p2_direct = (p2.dx != 0 || p2.dy != 0);
        }
        ctl->kb_move[ARC_P2].dx = 0; ctl->kb_move[ARC_P2].dy = 0;
        if (p2_direct) {
            ctl->p2_has_target = 0;
            ctl->p2_has_path = 0;
            int slid = 0;
            p2 = ctl_slide(ctl, ctl->scene->coop.p2x, ctl->scene->coop.p2y,
                           p2, &slid);
            if (slid) ctl->stats.p2_slides++;
        } else if (ctl->p2_has_target) {
            int cur_x = ctl->scene->coop.p2x;
            int cur_y = ctl->scene->coop.p2y;
            if (cur_x == ctl->p2_target_tx && cur_y == ctl->p2_target_ty) {
                ctl->p2_has_target = 0;
                ctl->p2_has_path = 0;
            } else if (ctl->p2_has_path) {
                if (!ctl_follow_p2_path(ctl, cur_x, cur_y, &p2)) {
                    ctl_plan_p2_astar(ctl, ctl->p2_target_tx, ctl->p2_target_ty);
                    ctl_follow_p2_path(ctl, cur_x, cur_y, &p2);
                }
                if (!ctl->p2_has_path && p2.dx == 0 && p2.dy == 0) {
                    ctl_plan_legacy(ctl, cur_x, cur_y,
                                    ctl->p2_target_tx, ctl->p2_target_ty, &p2,
                                    &ctl->p2_has_target,
                                    &ctl->stats.p2_blocked_steps);
                }
            } else {
                ctl_plan_legacy(ctl, cur_x, cur_y,
                                ctl->p2_target_tx, ctl->p2_target_ty, &p2,
                                &ctl->p2_has_target,
                                &ctl->stats.p2_blocked_steps);
            }
        }
    } else if (ctl->scene && ctl->scene->coop.p2 != ARC_COOP_SPECTATE) {
        ctl->kb_move[ARC_P2].dx = 0; ctl->kb_move[ARC_P2].dy = 0;
        if (pad_p2.dx != 0 || pad_p2.dy != 0) {
            int slid = 0;
            p2 = ctl_slide(ctl, ctl->scene->coop.p2x, ctl->scene->coop.p2y,
                           pad_p2, &slid);
            if (slid) ctl->stats.p2_slides++;
        }
    } else {
        (void)pad_p2;
        ctl->kb_move[ARC_P2].dx = 0; ctl->kb_move[ARC_P2].dy = 0;
    }

    arc_coop_move p1 = pad_p1;
    int p1_direct = (p1.dx != 0 || p1.dy != 0);
    if (p1_direct) {
        ctl->has_target = 0;
        ctl->has_path = 0;
    } else if (ctl->kb_move[ARC_P1].dx != 0 || ctl->kb_move[ARC_P1].dy != 0) {
        p1 = ctl->kb_move[ARC_P1];
        p1_direct = 1;
        ctl->has_target = 0;
        ctl->has_path = 0;
    } else if (ctl->has_target) {
        int cur_x = ctl->scene->coop.p1x;
        int cur_y = ctl->scene->coop.p1y;
        if (cur_x == ctl->target_tx && cur_y == ctl->target_ty) {
            ctl->has_target = 0;
            ctl->has_path = 0;
        } else if (ctl->has_path) {
            /* Follow the stamped A* path (no loader residency needed). A
             * stale or dropped path is replanned once from the current
             * tile; if pathing still cannot answer, fall through to the
             * legacy greedy planner below (B-105 behaviour). */
            if (!ctl_follow_path(ctl, cur_x, cur_y, &p1)) {
                ctl_plan_astar(ctl, ctl->target_tx, ctl->target_ty);
                ctl_follow_path(ctl, cur_x, cur_y, &p1);
            }
            if (!ctl->has_path && p1.dx == 0 && p1.dy == 0) {
                ctl_plan_legacy(ctl, cur_x, cur_y,
                                ctl->target_tx, ctl->target_ty, &p1,
                                &ctl->has_target,
                                &ctl->stats.p1_blocked_steps);
            }
        } else {
            ctl_plan_legacy(ctl, cur_x, cur_y,
                            ctl->target_tx, ctl->target_ty, &p1,
                            &ctl->has_target,
                            &ctl->stats.p1_blocked_steps);
        }
    }
    if (p1_direct) {
        int slid = 0;
        p1 = ctl_slide(ctl, ctl->scene->coop.p1x, ctl->scene->coop.p1y,
                       p1, &slid);
        if (slid) ctl->stats.p1_slides++;
    }
    ctl->kb_move[ARC_P1].dx = 0; ctl->kb_move[ARC_P1].dy = 0;

    arc_scene_step_res res = arc_scene_step(ctl->scene, p1, p2);
    if (res.p1_moved) {
        ctl->stats.p1_tile_steps++;
    }
    if (res.p1_blocked) {
        ctl->stats.p1_blocked_steps++;
    }
    if (res.p2_moved) {
        ctl->stats.p2_tile_steps++;
    }
    if (res.p2_blocked) {
        ctl->stats.p2_blocked_steps++;
    }
    if (ctl->has_target &&
        ctl->scene->coop.p1x == ctl->target_tx &&
        ctl->scene->coop.p1y == ctl->target_ty) {
        ctl->has_target = 0;
    }
    if (ctl->p2_has_target &&
        ctl->scene->coop.p2x == ctl->p2_target_tx &&
        ctl->scene->coop.p2y == ctl->p2_target_ty) {
        ctl->p2_has_target = 0;
    }

    ctl->center_tx = ctl->scene->coop.p1x;
    ctl->center_ty = ctl->scene->coop.p1y;
    if (ctl->set_center) {
        ctl->set_center(ctl->center_ctx, ctl->center_tx, ctl->center_ty);
    }

    /* B-108 lazy window migration: re-stamp the walk window once the camera
     * centre reaches its outer quarter band. The callback re-attaches the
     * fresh grid (dropping any stamped path — grid-local coordinates moved);
     * a pending target is re-planned against it on the same tick, so a walk
     * whose goal lay beyond the first window graduates from the legacy
     * greedy planner to A* as soon as the re-stamp covers it. */
    if (ctl->walk_migrate &&
        ctl->walk_migrate(ctl->walk_migrate_ctx,
                          ctl->center_tx, ctl->center_ty) == 1) {
        ctl->stats.walk_restamps++;
        if (ctl->has_target) {
            ctl_plan_astar(ctl, ctl->target_tx, ctl->target_ty);
        }
        if (ctl->p2_has_target) {
            ctl_plan_p2_astar(ctl, ctl->p2_target_tx, ctl->p2_target_ty);
        }
    }
}

void arc_realmap_ctl_get_stats(const arc_realmap_ctl *ctl, arc_realmap_stats *out)
{
    if (!out) return;
    if (!ctl) { memset(out, 0, sizeof *out); return; }
    *out = ctl->stats;
}
