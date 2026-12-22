#pragma once
#include <stdint.h>

// Each source byte holds four 2-bit pixels. Interleave their high bits in
// four lanes to transpose eight rows with one lookup per source byte.
static inline void keyboardBlit(const uint8_t *src, uint8_t *dst, bool all) {
  static uint32_t lanes[256];
  if (!lanes[255]) {
    for (unsigned b = 0; b < 256; ++b)
      for (unsigned i = 0; i < 4; ++i)
        lanes[b] |= ((b >> (2 * i + 1)) & 1u) << (8 * i);
  }
  for (int y = all ? 56 : 504; y < 960; y += 8) {
    const uint8_t *rows[8];
    for (int j = 0; j < 8; ++j)
      rows[j] = src + (y + j < 60 ? 0 : (y + j - 60) * 8 / 9) * 120;
    // Output column 0 repeats for each group of 8 source columns.
    for (int block = 0; block < 60; ++block) {
      uint32_t a = 0, b = 0;
      for (int n = 0; n < 8; n++) {
        const uint8_t *row = rows[n];
        a = (a << 1) | lanes[row[block * 2]];
        b = (b << 1) | lanes[row[block * 2 + 1]];
      }
      uint8_t *out = dst + (539 - block * 9) * 120 + y / 8;
      out[0] = out[-120] = (uint8_t)(a);
      out[-240] = (uint8_t)(a >> 8);
      out[-360] = (uint8_t)(a >> 16);
      out[-480] = (uint8_t)(a >> 24);
      out[-600] = (uint8_t)(b);
      out[-720] = (uint8_t)(b >> 8);
      out[-840] = (uint8_t)(b >> 16);
      out[-960] = (uint8_t)(b >> 24);
    }
  }
}
