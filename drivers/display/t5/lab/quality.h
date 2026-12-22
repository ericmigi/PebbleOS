// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stdbool.h>
#include <stdint.h>

// Caster 2f714ab Fast Grey, from the bench. One step per physical scan.
enum phase {
  Done,
  Mono,
  Hold,
  Grey
};
struct fast_grey {
  enum phase stage;
  uint8_t previous, left, lock;
};
static inline uint8_t fast_step(struct fast_grey *s, uint8_t shade) {
  uint8_t goal = shade >> 2, dir = 1 + (goal >> 1);
  bool reverse = ((s->previous ^ goal) & 2) != 0;
  if (s->stage == Grey) {
    uint8_t drive = s->left > 5 ? 2 - (s->previous >> 1) : 0;
    if (s->left)
      --s->left;
    else
      s->stage = Done;
    return drive;
  }
  if (s->stage == Mono && (!reverse || s->lock)) {
    if (s->left) {
      --s->left;
      if (s->lock)
        --s->lock;
    } else {
      s->stage = Hold;
      s->left = 1;
    }
    return 1 + (s->previous >> 1);
  }
  if (s->stage == Done && s->previous == goal)
    return 0;
  if (reverse || (s->stage == Done && (s->previous == 1 || s->previous == 2))) {
    s->left = s->stage == Mono ? 10 - s->left : 9;
    s->stage = Mono;
    s->lock = 2;
    s->previous = goal;
    return dir;
  }
  if (s->stage == Hold && s->left) {
    --s->left;
    return 0;
  }
  uint8_t drive = s->stage == Done ? dir : 0;
  s->previous = goal;
  s->stage = (goal == 1 || goal == 2) ? Grey : Done;
  s->left = s->stage == Grey ? 7 : 0;
  return drive;
}
// ED047TC1 camera anchors. Blend adjacent levels with blue noise.
static inline int anchor(int y, int noise) {
  static const int levels[] = {0, 79, 158, 213, 255};
  int i = 0;
  while (y > levels[i + 1])
    ++i;
  return i + ((y - levels[i]) * 256 > noise * (levels[i + 1] - levels[i]));
}
static inline bool bayer(int x, int y, int v) {
  static const int bias[4][4] = {{-8, 0, -6, 2}, {4, -4, 6, -2}, {-5, 3, -7, 1}, {7, -1, 5, -3}};
  return ((v + 10) >> 4) + bias[y & 3][x & 3] >= 8;
}
