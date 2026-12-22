// SPDX-License-Identifier: Apache-2.0
// Each pattern occupies y=192..703. Precompute every correction before enabling HV.
enum {
  Picture = 12 * Bytes + W * BookPitch,
  Pixels = 512 * W,
  Plane = Pixels / 8
};
static uint8_t *patterns, *commands;
static bool study_init(void) {
  patterns = pbl_psram_alloc(6 * Plane);
  commands = pbl_psram_alloc(24 * Plane * 2);
  if (!patterns || !commands)
    return false;
  const uint8_t *picture = images + Picture;
  const int8_t *noise = (const int8_t *)(picture + Pixels);
  uint8_t lut[16][22];
  for (int i = 0; i < 16; i++) {
    struct fast_grey s = {.previous = 3};
    for (int t = 0; t < 22; t++)
      lut[i][t] = fast_step(&s, i);
  }
  int16_t err[2][W + 2] = {0};
  for (int y = 0; y < 512; y++) {
    int16_t *cur = err[y & 1], *next = err[1 - (y & 1)];
    memset(next, 0, sizeof err[0]);
    for (int x = 0; x < W; x++) {
      int v = picture[y * W + x], a = v + (cur[x + 1] >> 4), delta = a - (a >= 128 ? 255 : 0);
      cur[x + 2] += 8 * delta;
      next[x] += 3 * delta;
      next[x + 1] += 4 * delta;
      next[x + 2] += delta;
      int n = noise[(y & 63) * 64 + (x & 63)], j = anchor(v, 128 + n);
      unsigned i = (W - 1 - x) * 64 + y / 8;
      bool dark[] = {v < 128, !bayer(x, y, v), v + n < 128, a < 128, false, j <= 2};
      for (int k = 0; k < 6; k++)
        if (dark[k])
          patterns[k * Plane + i] |= 128 >> (y & 7);
      for (int t = 0; t < 24; t++) {
        int drive = t < 22 ? lut[v >> 4][t]
                           : ((t - 22 < (j <= 2   ? j
                                         : j == 3 ? 2
                                                  : 0))
                                  ? (j <= 2 ? 2 : 1)
                                  : 0);
        if (drive)
          commands[(2 * t + drive - 1) * Plane + i] |= 1u << (y & 7);
      }
    }
  }
  return true;
}
static void study_page(int n) {
  memcpy(buf, layer(n + 6), Bytes);
  for (int g = 0; g < W; g++)
    memcpy(buf + g * Pitch + 24, patterns + n * Plane + g * 64, 64);
}
