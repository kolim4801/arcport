/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Deterministic input script replay parser (B-105, D-124).
 *
 * Text format, one event per line:
 *   t_ms kind args...
 * Kinds:
 *   key_down / key_up <name>
 *   mouse_move x y
 *   mouse_down / mouse_up <button> x y
 *   finger_down / finger_move / finger_up id x y
 *   pad_button p <name> 0|1
 *   pad_axis p <axis> value
 *
 * Lines starting with '#' are comments.
 * Returns -2 on malformed line with 1-based line number in *err_line.
 * No path is stored or echoed.
 */
#ifndef ARCPORT_INPUT_SCRIPT_H
#define ARCPORT_INPUT_SCRIPT_H

#include <stdint.h>
#include "input/action.h"
#include "input/event.h"

typedef struct {
    arc_input_event *events;
    int              count;
    int              cap;
    uint32_t         max_t_ms;
} arc_input_script;

void arc_input_script_init(arc_input_script *s);
void arc_input_script_free(arc_input_script *s);

/* Parses script file from path. Returns 0 on success, -1 on open failure,
 * -2 on malformed syntax (*err_line set to 1-based line number). */
int arc_input_script_load(arc_input_script *s, const char *path, int *err_line);

#endif /* ARCPORT_INPUT_SCRIPT_H */
