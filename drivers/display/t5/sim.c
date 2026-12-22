// SPDX-License-Identifier: Apache-2.0
#include "../sdl/display_sdl_bottom.h"
#include "panel.h"

#include <errno.h>
#include <string.h>

#include <pbl/shell/shell.h>
#include <pbl/system/psram.h>

static _Alignas(4) uint8_t s_psram[8U << 20];
static size_t s_used;
size_t pbl_psram_size(void) {
  return sizeof s_psram;
}
size_t pbl_psram_free(void) {
  return sizeof s_psram - s_used;
}
void *pbl_psram_alloc(size_t n) {
  if (!n || n > pbl_psram_free())
    return nullptr;
  void *p = s_psram + s_used;
  s_used += (n + 3u) & ~3u;
  return p;
}

// Panel response is illustrative. The digital waveforms come from the production path.
static uint8_t s_ink[T5_W * T5_H], s_screen[T5_W * T5_H];
int t5_power(bool on) {
  return 0;
}
int t5_scan(void) {
  struct t5_row row;
  for (int gate = 0; gate < T5_W; gate++) {
    t5_prepare(gate, &row);
    for (int j = 0; j < T5_WORDS; j++) {
      uint32_t active = row.black[j] | row.white[j];
      while (active) {
        unsigned bit = __builtin_ctz(active);
        unsigned i = (j * 32 + bit) * T5_W + T5_W - 1 - gate;
        int v = s_ink[i] + ((row.black[j] >> bit & 1) ? 1 : -1);
        s_ink[i] = v < 0 ? 0 : v > 7 ? 7 : v;
        // Both endpoints and one/two reverse pulses match the lab anchors.
        // Intermediate samples during motion are estimates.
        static const uint8_t luminance[] = {255, 234, 213, 195, 176, 158, 79, 0};
        s_screen[i] = luminance[s_ink[i]];
        active &= active - 1;
      }
    }
  }
  display_sdl_bottom_update_grey(s_screen);
  return 0;
}
void t5_sim_init(void) {
  display_sdl_bottom_set_geometry(T5_W, T5_H, nullptr);
  memset(s_screen, 0xff, sizeof s_screen);
  display_sdl_bottom_update_grey(s_screen);
}
static int prv_shot(const struct pbl_shell *sh, size_t argc, char **argv) {
  return argc == 2 ? display_sdl_bottom_save(argv[1]) : -EINVAL;
}
PBL_SHELL_CMD_REGISTER(sdlshot, nullptr, "Save T5 ink as BMP", prv_shot);
