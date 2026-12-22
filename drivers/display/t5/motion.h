// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stdint.h>

// Port of the T5 bench's independent bit-sliced Caster motion model.
// A word spans 32 source pixels. The first three pulses are indivisible.
struct t5_motion {
  uint32_t ink, active, left;
};

struct t5_planes {
  uint32_t n[4], one, two;
};

static inline uint32_t t5_step(struct t5_motion *s, struct t5_planes *m, uint32_t target,
                               unsigned depth) {
  const uint32_t change = s->ink ^ target;
  if (!s->left) {
    if (!change)
      return 0;
    s->ink = target;
    s->active = change;
    s->left = depth - 1;
    return change;
  }
  if (s->left != 255) {
    if (!change) {
      --s->left;
      return s->active;
    }
    for (unsigned k = 0; k < 4; ++k)
      m->n[k] = ((s->left >> k) & 1) ? s->active : 0;
    m->two = depth - s->left == 1 ? s->active : 0;
    m->one = depth - s->left == 2 ? s->active : 0;
  }
  const uint32_t busy = m->n[0] | m->n[1] | m->n[2] | m->n[3];
  const uint32_t start = change & ~(m->one | m->two);
  const uint32_t reversing = start & busy;
  const uint32_t fresh = start & ~busy;
  s->ink ^= start;
  m->one = m->two;
  m->two = start;
  uint32_t carry = 0, next = 0;
  // Start at depth-1, reverse to depth-remaining, otherwise decrement.
  for (unsigned k = 0; k < 4; ++k) {
    uint32_t prev = m->n[k] ^ reversing;
    uint32_t add = (busy & ~start) | (((depth + 1) >> k & 1) ? reversing : 0) |
                   (((depth - 1) >> k & 1) ? fresh : 0);
    uint32_t sum = prev ^ add;
    m->n[k] = sum ^ carry;
    next |= m->n[k];
    carry = (prev & add) | (sum & carry);
  }
  s->left = next ? 255 : 0;
  return busy | start;
}
