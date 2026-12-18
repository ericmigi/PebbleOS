/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <applib/graphics/reader_row_cache.h>
#include <clar.h>

void test_reader_row_cache__sections_and_highlights_do_not_alias(void) {
  ReaderRowKey keys[READER_CACHE_ROWS] = {0};
  int menus[2];
  for (unsigned i = 0; i < READER_CACHE_ROWS; ++i) {
    const uint32_t index = (i % 8) << 16;
    const void *menu = menus + i / 8;
    unsigned slot = reader_row_slot(keys, menu, index, 3);
    cl_assert(!keys[slot].menu);
    keys[slot] = (ReaderRowKey){.menu = menu, .index = index, .generation = 3};
  }
  for (unsigned i = 0; i < READER_CACHE_ROWS; ++i) {
    cl_assert_equal_i(i, reader_row_slot(keys, keys[i].menu, keys[i].index, 4));
  }
  keys[5].generation = 2;
  cl_assert_equal_i(5, reader_row_slot(keys, menus, 0x80000000U, 4));
}

void test_reader_row_cache__generation_wrap_keeps_recent_rows(void) {
  ReaderRowKey keys[READER_CACHE_ROWS];
  for (unsigned i = 0; i < READER_CACHE_ROWS; ++i) {
    keys[i] = (ReaderRowKey){.menu = keys, .index = i, .generation = 0};
  }
  keys[2].generation = UINT32_MAX;
  keys[9].generation = UINT32_MAX - 1;
  cl_assert_equal_i(9, reader_row_slot(keys, keys, READER_CACHE_ROWS, 0));
}
