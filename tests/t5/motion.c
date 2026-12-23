// SPDX-License-Identifier: Apache-2.0
#include "../../drivers/display/t5/motion.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

// Each panel pixel shows the page's pixel it stands for.
static void convert(void) {
  static uint32_t page[800][15], bits[540 * 30];
  for (int y = 0; y < 800; y++)
    for (int w = 0; w < 15; w++)
      page[y][w] = (uint32_t)rand() * 3;
  for (int w = 0; w < 15; w++)
    for (int block = 0; block < 30; block++)
      t5_convert(bits, (const uint8_t *)page, 60, w, block);
  for (int py = 0; py < 960; py++)
    for (int px = 0; px < 540; px++) {
      const int x = px * 8 / 9, y = py * 5 / 6;
      const int ink = (bits[(539 - px) * 30 + py / 32] >> (py % 32)) & 1;
      assert(ink == !((page[y][x / 32] >> (x % 32)) & 1));
    }
}

// Check every packed lane against an independent pulse counter.
int main(void) {
  convert();
  uint32_t random = 4589;
  for (unsigned depth = 7; depth <= 10; depth += 3) {
    int remaining[32] = {0}, hold[32] = {0}, level[32] = {0};
    uint32_t ink = 0, busy = 0;
    uint8_t left = 0;
    struct t5_planes planes = {0};
    uint32_t bits = 0;
    for (int t = 0; t < 50000; t++) {
      random = 1664525 * random + 1013904223;
      if (t % 192 >= 165)
        bits = 0;
      else if (t % 192 < 30 || !(random >> 30))
        bits = random;
      uint32_t drive = t5_step(&ink, &left, &busy, &planes, bits, depth);
      for (unsigned i = 0; i < 32; i++) {
        int goal = (bits >> i) & 1;
        int turned = goal != level[i] && (!remaining[i] || !hold[i]);
        int active = turned || remaining[i];
        if (turned) {
          level[i] = goal;
          remaining[i] = remaining[i] ? depth - remaining[i] : depth - 1;
          hold[i] = 2;
        } else if (remaining[i]) {
          remaining[i]--;
          if (hold[i])
            hold[i]--;
        }
        assert((int)((drive >> i) & 1) == active);
        assert((int)((ink >> i) & 1) == level[i]);
      }
    }
  }
  puts("motion decisions passed");
}
