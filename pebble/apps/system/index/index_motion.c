/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#ifdef CONFIG_APP_INDEX

#include "index_motion.h"

#include <pbl/util/math.h>
#include <pbl/util/trig.h>

#include <applib/ui/animation_timing.h>

#define NMAX ANIMATION_NORMALIZED_MAX

static Fixed_S32_16 prv_fraction(int32_t numerator, int32_t denominator) {
  return (Fixed_S32_16){.raw_value = numerator * 65536 / denominator};
}

static int32_t prv_ease_in_out(int32_t progress) {
  return animation_timing_curve(progress, AnimationCurveEaseInOut);
}

static int32_t prv_segmented(int32_t progress, int32_t index, uint32_t count, Fixed_S32_16 part) {
  return animation_timing_segmented(progress, index, count, part);
}

// Moook
////////////////////////////////////////////////////////////////////////////////

static const int8_t s_moook_in[] = {0, 1, 20};
static const int8_t s_moook_out[] = {4, 2, 1, 0};
#define MOOOK_MID   3
#define MOOOK_TOTAL (3 + MOOOK_MID + 4)

int32_t index_moook(int32_t progress, int32_t from, int32_t to) {
  const int32_t direction = from == to ? 0 : from < to ? 1 : -1;
  if (!direction || progress >= NMAX) {
    return to;
  }
  const int32_t frame =
      CLIP((progress * MOOOK_TOTAL + NMAX / (2 * MOOOK_TOTAL)) / NMAX, 0, MOOOK_TOTAL - 1);
  if (frame < 3) {
    return from + direction * s_moook_in[frame];
  }
  if (frame < 3 + MOOOK_MID) {
    const int32_t shifted = progress - 3 * NMAX / MOOOK_TOTAL;
    const int32_t mid = MOOOK_TOTAL * shifted / MOOOK_MID;
    const int32_t start = from + direction * s_moook_in[2];
    const int32_t end = to + direction * s_moook_out[0];
    return start + (int32_t)((int64_t)mid * (end - start) / NMAX);
  }
  return to + direction * s_moook_out[frame - 3 - MOOOK_MID];
}

int32_t index_ease_out_cubic(int32_t progress) {
  const int64_t rest = NMAX - progress;
  return NMAX - (int32_t)(rest * rest * rest / ((int64_t)NMAX * NMAX));
}

// Fling
////////////////////////////////////////////////////////////////////////////////

#define VELOCITY_MS  100
#define FLING_MIN    250
#define FLING_MAX    3600
#define FLING_TAU_MS 240

bool index_fling(const IndexTouchSample *trail, int count, uint32_t release_ms, int16_t from,
                 int16_t max, int16_t *distance, uint32_t *duration_ms) {
  if (count <= 0) {
    return false;
  }
  const IndexTouchSample *last = &trail[count - 1];
  const IndexTouchSample *first = last;
  for (int i = 0; i < count; i++) {
    if (last->ms - trail[i].ms <= VELOCITY_MS) {
      first = &trail[i];
      break;
    }
  }
  if (release_ms - last->ms > VELOCITY_MS || last->ms == first->ms) {
    return false;
  }
  const int32_t speed = (first->y - last->y) * 1000 / (int32_t)(last->ms - first->ms);
  if (ABS(speed) < FLING_MIN) {
    return false;
  }
  const int32_t velocity = CLIP(speed, -FLING_MAX, FLING_MAX);
  const int32_t d = CLIP(from + velocity * FLING_TAU_MS / 1000, 0, max) - from;
  if (ABS(d) < 3) {
    return false;
  }
  *distance = d;
  // Launched at the finger's speed: the curve starts at slope 3.
  *duration_ms = CLIP(3000 * ABS(d) / ABS(velocity), 100, 3 * FLING_TAU_MS);
  return true;
}

// Lift
////////////////////////////////////////////////////////////////////////////////

void index_lift_frame(const IndexLift *lift, int32_t progress, IndexLiftFrame *out) {
  const Fixed_S32_16 trail_point = prv_fraction(5, 6);
  const int32_t wave_out = NMAX * 2 / 5;
  const int32_t lead = prv_ease_in_out(prv_segmented(progress, 0, 2, trail_point));
  const int32_t trail = prv_ease_in_out(prv_segmented(progress, 1, 2, trail_point));
  const int32_t both = prv_ease_in_out(progress);
  out->lead = lead;
  out->top = lift->top + (lift->to_top - lift->top) * lead / NMAX;
  out->bottom = lift->bottom + (lift->to_bottom - lift->bottom) * trail / NMAX;
  out->x = lift->x + (lift->to_x - lift->x) * both / NMAX;
  out->w = lift->w + (lift->to_w - lift->w) * both / NMAX;
  out->radius = lift->radius + (lift->to_radius - lift->radius) * both / NMAX;
  out->half =
      (lift->half >= 0 && progress < wave_out) ? lift->half * (wave_out - progress) / wave_out : -1;
}

// Icon unfold and fly
////////////////////////////////////////////////////////////////////////////////

#define PEEK_ICON     80
#define DOT_STROKE    8
#define UNFOLD_EXPAND 8
#define FLY_EXPAND    10
#define FLY_BOUNCE    20
#define DELAY_STEPS   32

static int32_t prv_tween(int32_t progress, int32_t from, int32_t to) {
  return from + (to - from) * prv_ease_in_out(progress) / NMAX;
}

// gpoint_scale_to on one coordinate `value` of a `size` box.
static int32_t prv_scale_axis(int32_t value, int32_t size, const int16_t from[2], int32_t to_min,
                              int32_t to_range, int32_t progress) {
  return value + value * prv_tween(progress, from[1] - size, to_range - size) / size +
         prv_tween(progress, from[0], to_min);
}

// Towards `mid` (the target grown and pushed past by the bounce), then onto `to`.
static int32_t prv_two_stage(int32_t value, int32_t size, const int16_t from[2],
                             const int16_t mid[2], const int16_t to[2], int32_t first,
                             int32_t second) {
  const int32_t across = prv_scale_axis(value, size, from, mid[0], mid[1], first);
  const int16_t mid_box[2] = {0, mid[1]};
  return prv_scale_axis(across - mid[0], mid[1], mid_box, to[0] - mid[0], to[1], second) + mid[0];
}

void index_unfold_init(IndexUnfold *u, int16_t w, int16_t h, int16_t cx, int16_t cy, int16_t from_x,
                       int16_t from_y) {
  const int16_t expand = UNFOLD_EXPAND * h / PEEK_ICON;
  *u = (IndexUnfold){
    .size = {w, h},
    .large = {{cx - w / 2, w}, {cy - h / 2, h}},
    .from = {{from_x, 0}, {from_y, 0}},
    .unfold_mid = {{cx - w / 2 - expand, w + 2 * expand}, {cy - h / 2 - expand, h + 2 * expand}},
    .dot_stroke = MAX(1, (DOT_STROKE * h + PEEK_ICON / 2) / PEEK_ICON),
  };
  index_unfold_retarget(u, u->large[0][0], u->large[1][0], w, h);
}

void index_unfold_retarget(IndexUnfold *u, int16_t x, int16_t y, int16_t w, int16_t h) {
  // The bounce overshoots along the line of travel.
  const int32_t dx = x - u->large[0][0];
  const int32_t dy = y - u->large[1][0];
  const int32_t magnitude = integer_sqrt((int64_t)dx * dx + (int64_t)dy * dy);
  const int16_t bounce_x = magnitude ? FLY_BOUNCE * dx / magnitude : 0;
  const int16_t bounce_y = magnitude ? FLY_BOUNCE * dy / magnitude : 0;
  u->to[0][0] = x;
  u->to[0][1] = w;
  u->to[1][0] = y;
  u->to[1][1] = h;
  u->fly_mid[0][0] = x - FLY_EXPAND + bounce_x;
  u->fly_mid[0][1] = w + 2 * FLY_EXPAND;
  u->fly_mid[1][0] = y - FLY_EXPAND + bounce_y;
  u->fly_mid[1][1] = h + 2 * FLY_EXPAND;
}

void index_unfold_span(const IndexUnfold *u, int axis, uint32_t elapsed, int16_t out[2]) {
  const int32_t size = u->size[axis];
  if (elapsed < INDEX_UNFOLD_MS + INDEX_HOLD_MS) {
    // Out of a point, past the icon's size, back onto it.
    const Fixed_S32_16 part = prv_fraction(3, 4);
    const int32_t progress = elapsed >= INDEX_UNFOLD_MS ? NMAX : elapsed * NMAX / INDEX_UNFOLD_MS;
    const int32_t first = prv_segmented(progress, 0, 2, part);
    const int32_t second = prv_segmented(progress, 1, 2, part);
    out[0] =
        prv_two_stage(0, size, u->from[axis], u->unfold_mid[axis], u->large[axis], first, second);
    out[1] = prv_two_stage(size, size, u->from[axis], u->unfold_mid[axis], u->large[axis], first,
                           second);
    return;
  }
  // The edge facing the target leaves first, the far edge last.
  const Fixed_S32_16 part = prv_fraction(2, 3);
  const uint32_t fly = elapsed - INDEX_UNFOLD_MS - INDEX_HOLD_MS;
  const int32_t progress = fly >= INDEX_FLY_MS ? NMAX : fly * NMAX / INDEX_FLY_MS;
  const int32_t first = prv_segmented(progress, 0, 2, part);
  const int32_t second = prv_segmented(progress, 1, 2, part);
  const int16_t *to = u->to[axis];
  const int16_t *large = u->large[axis];
  const bool leading_low = to[0] + to[1] / 2 <= large[0] + large[1] / 2;
  const int32_t lead = leading_low ? 0 : DELAY_STEPS - 1;
  const int32_t trail = leading_low ? DELAY_STEPS - 1 : 0;
  out[0] = prv_two_stage(0, size, large, u->fly_mid[axis], to,
                         prv_segmented(first, lead, DELAY_STEPS, part),
                         prv_segmented(second, lead, DELAY_STEPS, part));
  out[1] = prv_two_stage(size, size, large, u->fly_mid[axis], to,
                         prv_segmented(first, trail, DELAY_STEPS, part),
                         prv_segmented(second, trail, DELAY_STEPS, part));
}

uint8_t index_unfold_stroke(const IndexUnfold *u, uint8_t native, uint32_t elapsed) {
  if (!native || elapsed >= INDEX_UNFOLD_MS + INDEX_HOLD_MS) {
    return native;
  }
  // Over the first quarter of the unfold.
  const int32_t unfold = elapsed >= INDEX_UNFOLD_MS ? NMAX : elapsed * NMAX / INDEX_UNFOLD_MS;
  const int32_t progress = prv_ease_in_out(unfold >= NMAX / 4 ? NMAX : unfold * 4);
  const int32_t eighths = u->dot_stroke * 8 + (native - u->dot_stroke) * 8 * progress / NMAX;
  return (eighths + 4) >> 3;
}

// Card icon stretch
////////////////////////////////////////////////////////////////////////////////

void index_icon_span(int16_t rest, int16_t size, int16_t from, int16_t to, int32_t progress,
                     int16_t out[2]) {
  const Fixed_S32_16 stretch_point = prv_fraction(5, 6);
  const int32_t start = rest - from;
  const int32_t end = rest - to;
  const int32_t first = prv_segmented(progress, 0, 2, stretch_point);
  const int32_t second = prv_segmented(progress, 1, 2, stretch_point);
  const bool up = end < start;
  out[0] = index_moook(up ? first : second, start, end);
  out[1] = index_moook(up ? second : first, start + size, end + size);
}

// Listening
////////////////////////////////////////////////////////////////////////////////

int32_t index_open_q10(uint32_t elapsed) {
  const int64_t t = MIN(elapsed, INDEX_EXPAND_MS) * 1024 / INDEX_EXPAND_MS;
  const int64_t u = t - 1024;
  return 1024 + 2 * u * u * u / (1024 * 1024) + u * u / 1024;
}

int16_t index_ripple_bump(int n, uint32_t elapsed) {
  const int32_t start = INDEX_RIPPLE_DELAY + n * INDEX_RIPPLE_STAGGER;
  const int32_t t = (int32_t)elapsed - start;
  if (t <= 0 || t >= INDEX_RIPPLE_MS) {
    return 0;
  }
  const int32_t s = sin_lookup(t * (TRIG_MAX_ANGLE / 2) / INDEX_RIPPLE_MS);
  return ((10 - (n >> 1)) * s + TRIG_MAX_RATIO / 2) / TRIG_MAX_RATIO;
}

int32_t index_squash_q10(uint32_t elapsed) {
  const int32_t s = MIN(elapsed, 150) * 1024 / 150;
  return s * s / 1024;
}

#endif
