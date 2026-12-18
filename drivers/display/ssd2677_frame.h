/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define SSD2677_PLANE (800U * 480U / 8U)

struct ssd2677_frame {
  uint8_t base[SSD2677_PLANE];
  uint8_t light[SSD2677_PLANE];
  uint8_t dark[SSD2677_PLANE];
};

static inline void ssd2677_map_row(struct ssd2677_frame *frame, unsigned y, bool flip,
                                   const uint8_t *cells) {
  const unsigned col = flip ? y : 799 - y;
  const uint8_t bit = 0x80U >> (col % 8);
  for (unsigned x = 0; x < 480; ++x) {
    unsigned level = (cells[x / 4] >> (2 * (x % 4))) & 3;
    unsigned i = (flip ? 479 - x : x) * 100 + col / 8;
    if (level == 1)
      frame->light[i] |= bit;
    if (level == 2)
      frame->dark[i] |= bit;
  }
}

struct ssd2677_plan {
  unsigned changed;
  bool overlay;
};

// Keep unchanged grey pixels out of both drives. White-to-white also
// excludes them from the fast waveform's black reinforcement.
static inline struct ssd2677_plan ssd2677_prepare(struct ssd2677_frame *old,
                                                  struct ssd2677_frame *next, bool defer) {
  struct ssd2677_plan plan = {0};
  for (unsigned i = 0; i < SSD2677_PLANE; ++i) {
    uint8_t previous = old->light[i] | old->dark[i];
    uint8_t target = next->light[i] | next->dark[i];
    old->light[i] &= next->light[i];
    old->dark[i] &= next->dark[i];
    uint8_t kept = old->light[i] | old->dark[i];
    // The factory overlay lightens a black base. Force an explicit transition
    // for any old grey pixel moving to a different level.
    next->base[i] = (next->base[i] & ~target) | kept;
    old->base[i] = (old->base[i] & ~previous) | (~next->base[i] & previous) | kept;
    plan.changed += old->base[i] != next->base[i];
    if (defer) {
      next->light[i] = old->light[i];
      next->dark[i] = old->dark[i];
    } else {
      plan.overlay |= target != kept;
    }
  }
  return plan;
}

// Each pixel carries its previous level in bit 1 and its target in bit 0.
static inline uint8_t ssd2677_pair(uint8_t old, uint8_t next) {
  static const uint8_t spread[] = {0, 1, 4, 5, 16, 17, 20, 21, 64, 65, 68, 69, 80, 81, 84, 85};
  return (spread[old & 15] << 1) | spread[next & 15];
}
