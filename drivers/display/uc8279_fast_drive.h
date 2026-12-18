/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include "epd_fast_plan.h"

struct uc8279_fast_drive {
  bool motion;
  bool scroll_images;
  bool track_masks;
  uint8_t frames;
};

// Select the plane encoding and LUT duration together. A multi-pulse video plan
// meters its dose over successive scans. Only single-pulse motion groups frames.
static inline struct uc8279_fast_drive uc8279_fast_drive_for_plan(const struct epd_fast_plan *plan,
                                                                  bool uc8179,
                                                                  uint8_t base_frames) {
  const bool motion = plan->mode == EPD_FAST_PLAN_MONO_FULL && plan->mem.pixels;
  const bool grouped =
      motion && !uc8179 && plan->cfg.mono_black_pulses == 1 && plan->cfg.mono_white_pulses == 1;
  const bool scroll = grouped && plan->scrolling;
  return (struct uc8279_fast_drive){
    .motion = motion,
    .scroll_images = scroll,
    .track_masks = !motion || (grouped && !scroll),
    .frames = grouped ? (scroll ? 4U : 5U) : base_frames,
  };
}
