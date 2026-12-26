/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Umbrella include for the platform-independent input layer (B-007).
 * Pure C, no SDL/OS types (CLAUDE.md). A platform adapter
 * (src/platform/input_sdl.c) produces arc_input_event; translators here turn
 * those into arc_action for the engine. See docs/ARCHITECTURE.md "input module". */
#ifndef ARCPORT_INPUT_H
#define ARCPORT_INPUT_H
#include "input/action.h"
#include "input/event.h"
#include "input/bindings.h"
#include "input/mouse_kbd.h"
#include "input/gamepad.h"
#include "input/touch.h"
#include "input/detect.h"
#endif /* ARCPORT_INPUT_H */
