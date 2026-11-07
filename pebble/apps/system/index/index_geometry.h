/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <pbl/util/math.h>

// The Alloy app's layout (theme.js, chat.js, listen.js). The page is Emery's 200 px column; on
// round it is centred, under a header pushed down, above a taller dock, so it sits in the
// circle's inscribed square.
#define WIDTH  PBL_DISPLAY_WIDTH
#define HEIGHT PBL_DISPLAY_HEIGHT
#if PBL_ROUND
#define COLUMN        220
#define HEADER_TOP    20
#define BAR_HEIGHT    38
#define BANNER_HEIGHT 36
#else
#define COLUMN        200
#define HEADER_TOP    0
#define BAR_HEIGHT    29
#define BANNER_HEIGHT (WIDTH >= 200 ? 38 : 30)
#endif
#define LEFT ((WIDTH - COLUMN) / 2)

// The dock: 45 dots of divider, the mic's bubble on it, a bar below.
#define BAR_TOP       (HEIGHT - BAR_HEIGHT)
#define DOCK_TOP      (BAR_TOP - 20)
#define DIVIDER_DOTS  45
#define DIVIDER_PITCH 4
#define DIVIDER_DOT   2
#define DIVIDER_SIDE  15
#define DIVIDER_WIDTH ((DIVIDER_DOTS - 1) * DIVIDER_PITCH + DIVIDER_DOT)
#define DIVIDER_LEFT  ((WIDTH - DIVIDER_WIDTH) / 2)
#define DOCK_X        (WIDTH / 2)
#define BUBBLE_Y      (BAR_TOP + 1)
#define BUBBLE_RADIUS 18
#define PILL_RADIUS   12
// While recording, the system's Listening banner covers the bottom: the pill rises clear of it.
#define RAISE      MAX(0, BUBBLE_Y + BUBBLE_RADIUS - (HEIGHT - BANNER_HEIGHT) + 1)
#define MIC_WIDTH  21
#define MIC_HEIGHT 28

// The waveform: the divider's middle 31 dots as bars, reaching 13 rows each way.
#define BAR_WIDTH     2
#define BAR_REACH     13
#define WAVE_HALF     (INDEX_WAVE_BARS / 2)
#define WAVE_LEFT     (DIVIDER_LEFT + ((DIVIDER_DOTS - INDEX_WAVE_BARS) / 2) * DIVIDER_PITCH)
#define REVEAL_MARGIN 9
// The X left of the pill drops the recording; the pill gives up its room, and the bars there.
#define X_RADIUS 14
#define X_SPACE  (2 * X_RADIUS + 8)
#define X_CENTER (DIVIDER_LEFT + X_RADIUS)
#define X_ARM    5
#define TAP_SLOP 8
#define FIRST_BAR \
  ((X_SPACE + REVEAL_MARGIN - (WAVE_LEFT - DIVIDER_LEFT) + DIVIDER_PITCH - 1) / DIVIDER_PITCH)

// Entries: replies at the left with a tail, questions at the right with theirs.
#define MARGIN       12
#define BUBBLE_INSET 20
#define CARD_MARGIN  6
#define RADIUS       7
// A card's bottom-left corner is cut away for its 36 px icon, which rises 15 px above the
// bottom edge and hangs below it.
#define CUT_WIDTH       40
#define CUT_HEIGHT      19
#define ICON_SIZE       36
#define ICON_ABOVE      15
#define ICON_BELOW      (ICON_SIZE - 1 - ICON_ABOVE)
#define CARD_TEXT_INSET 10
#define TAIL_BELOW      3

// The cube: a dot morphs into a square, the square unfolds into a turning cube; stopped, it
// folds back and closes into a dot. Radii in 1/256 px.
#define DOT_Q8            256
#define SQUARE_Q8         4992
#define POP_Q8            6077
#define MORPH_MS          240
#define REVEAL_MS         240
#define TURN_MS           380
#define MOVE_MS           480
#define LOOP_MS           (MOVE_MS * 4)
#define REVEAL_LAST_FRAME 12
#define TURN_LAST_FRAME   16
#define CUBE_HALF         25

enum {
  CubeOpening,
  CubeLoop,
  CubeClosing
};
