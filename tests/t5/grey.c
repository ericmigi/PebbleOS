// SPDX-License-Identifier: Apache-2.0
#include "../../drivers/display/t5/grey.h"

#include <assert.h>
#include <stdio.h>

int main(void) {
  // Cover every phase of the 480x800 -> 540x960 filter, including its edges.
  static uint8_t src[800][480];
  for (unsigned y = 0; y < 800; ++y)
    for (unsigned x = 0; x < 480; ++x)
      src[y][x] = (x * 13 + y * 7) % 4;
  for (int y = 0; y < 960; y++) {
    int top = y * 5 / 6, bottom = (y * 5 + 4) / 6;
    int dy = top == bottom ? 0 : (y * 5 + 4) % 6 + 1;
    for (int x = 0; x < 540; x++) {
      int sum = 0;
      for (int j = 0; j < 5; j++)
        for (int i = 0; i < 8; i++)
          sum += src[(y * 5 + j) / 6][(x * 8 + i) / 9];
      assert(t5_luminance(src[top], src[bottom], x, dy) == 15u - (sum + 4) / 8);
    }
  }
  // Check the actual blue-noise tile used by the driver.
  FILE *tile = fopen("../../drivers/display/t5/lab/dataref/noise.mem", "r");
  assert(tile);
  static const int levels[] = {0, 79, 158, 213, 255};
  int previous = -1;
  for (int tone = 0; tone < 16; tone++) {
    int total = 0;
    rewind(tile);
    for (int i = 0; i < 4096; i++) {
      unsigned value;
      assert(fscanf(tile, "%x", &value) == 1);
      unsigned level = t5_anchor(tone, 128 + (int8_t)value);
      assert(level < 5);
      total += levels[level];
    }
    assert(total > previous);
    assert(total >= (tone * 17 - 2) * 4096 && total <= (tone * 17 + 2) * 4096);
    previous = total;
  }
  fclose(tile);
  puts("Full-panel coverage and 16 increasing patch means passed");
}
