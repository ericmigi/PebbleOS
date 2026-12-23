// SPDX-License-Identifier: Apache-2.0
#include "../sdl/display_sdl_bottom.h"
#include "panel.h"

#include <errno.h>
#include <stdatomic.h>
#include <string.h>

#include <pbl/kernel/delay.h>
#include <pbl/kernel/thread.h>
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
static void prv_scan(void) {
  struct t5_row row;
  for (int gate = 0; gate < T5_W; gate++) {
    const unsigned flip = t5_prepare(gate, &row) ? 7 : 0;
    for (int j = 0; j < T5_WORDS; j++) {
      uint32_t active = row.black[j] | row.white[j];
      while (active) {
        unsigned bit = __builtin_ctz(active);
        unsigned i = (j * 32 + (bit ^ flip)) * T5_W + T5_W - 1 - gate;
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
}

// Stands in for core 1
static struct pbl_thread s_thread;
PBL_THREAD_STACK_DEFINE(s_stack, 16384);
static atomic_bool s_run, s_scanning;
static void prv_scanner(void *unused) {
  for (;;) {
    if (!s_run) {
      s_scanning = false;
      pbl_sleep_ms(1);
      continue;
    }
    s_scanning = true;
    const uint64_t start = pbl_uptime_ms();
    t5_frame_begin();
    prv_scan();
    t5_frame_end();
    // One sleep: a Mac stretches short ones in a background process
    const uint64_t spent = pbl_uptime_ms() - start;
    if (spent < 1000 / T5_HZ)
      pbl_sleep_ms(1000 / T5_HZ - spent);
  }
}
void t5_run(bool on) {
  s_run = on;
  while (s_scanning != on)
    pbl_sleep_ms(1);
}
bool t5_failed(void) {
  return false;
}
void t5_sim_init(void) {
  display_sdl_bottom_set_geometry(T5_W, T5_H, nullptr);
  memset(s_screen, 0xff, sizeof s_screen);
  display_sdl_bottom_update_grey(s_screen);
  const struct pbl_thread_attr attr = {
    .name = "T5Sim",
    .entry = prv_scanner,
    .prio = CONFIG_KERNEL_MAIN_THREAD_PRIO,
    .stack = s_stack,
    .stack_size = sizeof s_stack,
    .privileged = true,
  };
  pbl_thread_create(&s_thread, &attr);
}
static int prv_shot(const struct pbl_shell *sh, size_t argc, char **argv) {
  return argc == 2 ? display_sdl_bottom_save(argv[1]) : -EINVAL;
}
PBL_SHELL_CMD_REGISTER(sdlshot, nullptr, "Save T5 ink as BMP", prv_shot);
