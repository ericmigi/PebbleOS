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
struct t5_row {
  uint32_t black[T5_WORDS], white[T5_WORDS];
};
void t5_prepare(int gate, struct t5_row *out);
int t5_scan(void);
int t5_power(bool on);
void t5_sim_init(void);
