// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stdbool.h>
#include <stdint.h>
enum {
  T5_W = 540,
  T5_H = 960,
  T5_WORDS = 30,
  T5_COUNT = T5_W * T5_WORDS
};
#ifdef CONFIG_SOC_POSIX
struct t5_row {
  uint32_t black[T5_WORDS], white[T5_WORDS];
};
#else
// As the panel takes it: two bits a pixel, 1 black and 2 white
struct t5_row {
  uint32_t out[T5_WORDS][2];
};
extern uint16_t t5_spread[2][256];  // eight pixels to pairs of bits, bottom one first or top one
#endif
// display.c, run by the scanner: what to drive. t5_prepare() returns whether the first pixel of
// each byte is its top bit instead of its bottom one.
void t5_frame_begin(void);
bool t5_prepare(int gate, struct t5_row *out);
void t5_frame_end(void);
unsigned t5_scans(void);
// The panel. Between t5_run(true) and t5_run(false) the scanner scans it 84 times a second by
// itself, until a transfer fails.
enum {
  T5_HZ = 84
};
int t5_power(bool on);
void t5_run(bool on);
bool t5_failed(void);
void t5_sim_init(void);
