/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdint.h>

enum {
  READER_CACHE_ROWS = 16
};

typedef struct {
  const void *menu;
  uint32_t index, generation;
  int height;
} ReaderRowKey;

// A section commonly starts at row zero. Match the full key before evicting
// the oldest row, keeping entries used by the current render until last.
static inline unsigned reader_row_slot(const ReaderRowKey *keys, const void *menu, uint32_t index,
                                       uint32_t generation) {
  unsigned oldest = 0;
  uint32_t max_age = 0;
  for (unsigned i = 0; i < READER_CACHE_ROWS; ++i) {
    if (keys[i].menu == menu && keys[i].index == index) {
      return i;
    }
    const uint32_t age = keys[i].menu ? generation - keys[i].generation : UINT32_MAX;
    if (age > max_age) {
      max_age = age;
      oldest = i;
    }
  }
  return oldest;
}
