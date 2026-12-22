// SPDX-License-Identifier: Apache-2.0
#include "../../drivers/display/t5/motion.h"

#include <assert.h>
#include <stdio.h>

// Check every packed lane against an independent pulse counter.
int main(void) {
  uint32_t random = 4589;
  for (unsigned depth = 7; depth <= 10; depth += 3) {
    int remaining[32] = {0}, hold[32] = {0}, level[32] = {0};
    struct t5_motion state = {0};
    struct t5_planes planes = {0};
    uint32_t bits = 0;
    for (int t = 0; t < 50000; t++) {
      random = 1664525 * random + 1013904223;
      if (t % 192 >= 165)
        bits = 0;
      else if (t % 192 < 30 || !(random >> 30))
        bits = random;
      uint32_t drive = t5_step(&state, &planes, bits, depth);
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
        assert((int)((state.ink >> i) & 1) == level[i]);
      }
    }
  }
  puts("3,200,000 motion decisions passed");
}
