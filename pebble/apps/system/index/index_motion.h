/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

//! The Alloy app's motion, on the firmware's normalised progress (0..ANIMATION_NORMALIZED_MAX).

//! Timeline's Up / Down curve (interpolate_moook_soft with 3 middle frames): a wind-up of 0, 1
//! and 20 px towards `to`, 3 linear frames, an overshoot of 4, 2, 1 and 0 px. 33 ms a frame.
#define INDEX_MOOOK_MS 330
int32_t index_moook(int32_t progress, int32_t from, int32_t to);

//! A touch fling's coast: 1 - (1 - t)^3.
int32_t index_ease_out_cubic(int32_t progress);

//! A finger sample.
typedef struct {
  int16_t y;
  uint32_t ms;
} IndexTouchSample;

#define INDEX_FLING_SAMPLES 3

//! The coast after a drag let go at `release_ms`, from the finger's speed over its last 100 ms
//! (the system's ScrollLayer constants). `from` is the page offset, `max` its largest.
//! @return false when there is no fling
bool index_fling(const IndexTouchSample *trail, int count, uint32_t release_ms, int16_t from,
                 int16_t max, int16_t *distance, uint32_t *duration_ms);

//! The lift: the dock's pill becomes the question's bubble. Top edge leads, bottom follows 1/6
//! behind; the waveform is gone 2/5 of the way up.
typedef struct {
  int16_t x, w, radius; //!< the pill at the start
  int16_t top, bottom;  //!< its rows at the start
  int16_t half;         //!< waveform bars either side of the middle, -1 for none
  int16_t to_x, to_w;   //!< the question's bubble
  int16_t to_top, to_bottom;
  int16_t to_radius;
} IndexLift;

typedef struct {
  int16_t x, w, radius, top, bottom, half;
  int32_t lead; //!< the leading edge's eased progress: the page scrolls with it
} IndexLiftFrame;

#define INDEX_LIFT_MS 300
void index_lift_frame(const IndexLift *lift, int32_t progress, IndexLiftFrame *out);

//! The notification peek's icon transition: the icon unfolds out of a dot, holds, then flies to
//! a box, stretching along its path. Boxes per axis (0 x, 1 y) are {min, range}.
#define INDEX_UNFOLD_MS 500
#define INDEX_HOLD_MS   300
#define INDEX_FLY_MS    300

typedef struct {
  int16_t size[2];     //!< the art's
  int16_t large[2][2]; //!< where it holds
  int16_t from[2][2];  //!< the dot it unfolds out of
  int16_t unfold_mid[2][2];
  int16_t to[2][2]; //!< where it flies
  int16_t fly_mid[2][2];
  uint8_t dot_stroke;
} IndexUnfold;

//! Centred on (cx, cy), out of (from_x, from_y); it flies to itself until retargeted.
void index_unfold_init(IndexUnfold *u, int16_t w, int16_t h, int16_t cx, int16_t cy, int16_t from_x,
                       int16_t from_y);
void index_unfold_retarget(IndexUnfold *u, int16_t x, int16_t y, int16_t w, int16_t h);
//! The icon's extent on `axis` at `elapsed` ms: [first pixel, past the last].
void index_unfold_span(const IndexUnfold *u, int axis, uint32_t elapsed, int16_t out[2]);
//! A command's stroke width at `elapsed`: from the dot's to its own while unfolding.
uint8_t index_unfold_stroke(const IndexUnfold *u, uint8_t native, uint32_t elapsed);

//! A card icon's rows in an Up / Down step from `from` to `to` (page offsets), at `progress`:
//! the edge facing the travel leads. `rest` is its top at offset 0, `size` its height.
void index_icon_span(int16_t rest, int16_t size, int16_t from, int16_t to, int32_t progress,
                     int16_t out[2]);

//! The listening pill opens over INDEX_OPEN_MS, overshooting (ease-out-back): 0..1024+.
#define INDEX_EXPAND_MS 300
int32_t index_open_q10(uint32_t elapsed);

//! A waveform bar `n` from the middle rises as the ripple passes: rows, 0 when it has passed.
#define INDEX_RIPPLE_DELAY   50
#define INDEX_RIPPLE_STAGGER 16
#define INDEX_RIPPLE_MS      240
#define INDEX_OPEN_MS        (INDEX_RIPPLE_DELAY + 15 * INDEX_RIPPLE_STAGGER + INDEX_RIPPLE_MS)
int16_t index_ripple_bump(int n, uint32_t elapsed);

//! The mic squashing flat as the pill opens: 0..1024 (ease-in over 150 ms).
int32_t index_squash_q10(uint32_t elapsed);
