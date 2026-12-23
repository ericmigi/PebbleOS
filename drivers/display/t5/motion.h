// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stdint.h>

// Port of the T5 bench's independent bit-sliced Caster motion model.
// A word spans 32 source pixels. The first three pulses are indivisible.
struct t5_planes {
  uint32_t n[4], one, two;
};

// ink: what each pixel is or is turning into. left: pulses to come for the pixels in active, or
// 255 when the word's pixels are at different points and planes count for each.
static inline uint32_t t5_step(uint32_t *ink, uint8_t *left, uint32_t *active, struct t5_planes *m,
                               uint32_t target, unsigned depth) {
  const uint32_t change = *ink ^ target;
  if (!*left) {
    if (!change)
      return 0;
    *ink = target;
    *active = change;
    *left = depth - 1;
    return change;
  }
  if (*left != 255) {
    if (!change) {
      --*left;
      return *active;
    }
    for (unsigned k = 0; k < 4; ++k)
      m->n[k] = ((*left >> k) & 1) ? *active : 0;
    m->two = depth - *left == 1 ? *active : 0;
    m->one = depth - *left == 2 ? *active : 0;
  }
  const uint32_t busy = m->n[0] | m->n[1] | m->n[2] | m->n[3];
  const uint32_t start = change & ~(m->one | m->two);
  const uint32_t reversing = start & busy;
  const uint32_t fresh = start & ~busy;
  *ink ^= start;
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
  *left = next ? 255 : 0;
  return busy | start;
}

// Bit j of word k becomes bit k of word j.
static inline void t5_transpose(uint32_t a[32]) {
  uint32_t m = 0xffff;
  for (unsigned j = 16; j; j >>= 1, m ^= m << j)
    for (unsigned k = 0; k < 32; k = (k + j + 1) & ~j) {
      const uint32_t t = ((a[k] >> j) ^ a[k + j]) & m;
      a[k + j] ^= t;
      a[k] ^= t << j;
    }
}

// Panel columns [w * 36, w * 36 + 36) by rows [block * 32, block * 32 + 32) of a 480 x 800 page, a
// set bit being paper, into bits (ink, in gate order): 9 columns to 8 pixels, 6 rows to 5.
static inline void t5_convert(uint32_t *bits, const uint8_t *page, unsigned pitch, unsigned w,
                              unsigned block) {
  uint32_t a[32];
  for (unsigned j = 0; j < 32; ++j)
    a[j] = ~((const uint32_t *)(page + (block * 32 + j) * 5 / 6 * pitch))[w];
  t5_transpose(a);
  uint32_t *to = bits + (539 - w * 36) * 30 + block;
  for (unsigned k = 0; k < 32; ++k)
    for (unsigned n = k % 8 ? 1 : 2; n; --n, to -= 30)
      if (*to != a[k])  // spares the cache line's way back
        *to = a[k];
}
