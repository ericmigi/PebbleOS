// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "lab/quality.h"

#include <stdbool.h>
#include <stdint.h>

// Each logical pixel covers 9 x 6 units. A physical pixel covers 8 x 5.
// Integrate at most four source samples, including the last row and column.
static inline unsigned t5_luminance(const uint8_t *row, const uint8_t *next, int px, int dy) {
  int x = px * 8 / 9;
  int dx = (px * 8) % 9 - 1;
  int a = row[x], b = next[x];
  int ink = (a * (5 - dy) + b * dy) * 8;
  if (dx > 0) {
    ink += ((row[x + 1] - a) * (5 - dy) + (next[x + 1] - b) * dy) * dx;
  }
  return 15 - (ink + 4) / 8;
}

// Five measured anchors and spatial mixing represent 16 requested tones.
// Hardware never gets an interpolated or unmeasured pulse duration.
static inline unsigned t5_anchor(unsigned tone, unsigned noise) {
  return anchor(tone * 17, noise);
}
