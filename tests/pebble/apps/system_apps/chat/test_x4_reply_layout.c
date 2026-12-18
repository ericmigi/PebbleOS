/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "../../../../pebble/apps/system/chat/x4_reply_layout.h"

#include <string.h>

#include <clar.h>

static void prv_check(const char *text) {
  X4ReplyLayout layout;
  x4_reply_layout(&layout, text);
  unsigned start = 0;
  cl_assert(layout.count <= X4_REPLY_MAX_LINES);
  for (unsigned i = 0; i < layout.count; ++i) {
    int width = 0;
    cl_assert(layout.end[i] > start);
    while (start < layout.end[i]) {
      width += x4_reply_advance(layout.font, text[start++]);
    }
    cl_assert(width <= X4_REPLY_LINE_WIDTH);
  }
  cl_assert_equal_i(start, strlen(text));
  cl_assert((layout.count - 1) * x4_reply_line_height(&layout) <= 224);
}

void test_x4_reply_layout__wraps_between_words_without_modifying_text(void) {
  const char *text = "Meet me at the station after lunch and we can walk over to the park.";
  X4ReplyLayout layout;
  x4_reply_layout(&layout, text);
  cl_assert(layout.count > 1);
  for (unsigned i = 1; i < layout.count; ++i) {
    cl_assert_equal_i(text[layout.end[i - 1] - 1], ' ');
  }
  prv_check(text);
}

void test_x4_reply_layout__every_printable_key_fits_at_the_limit(void) {
  char text[X4_REPLY_MAX_BYTES + 1] = {0};
  for (char ch = 32; ch < 127; ++ch) {
    memset(text, ch, X4_REPLY_MAX_BYTES);
    prv_check(text);
    for (int i = 12; i < X4_REPLY_MAX_BYTES; i += 13) {
      text[i] = ' ';
    }
    prv_check(text);
  }
}

void test_x4_reply_layout__backspace_restores_large_type_and_single_line(void) {
  X4ReplyLayout layout;
  char text[X4_REPLY_MAX_BYTES + 1] = {0};
  memset(text, 'W', X4_REPLY_MAX_BYTES);
  x4_reply_layout(&layout, text);
  cl_assert(layout.font == &ios_x4_font_title);
  for (int i = X4_REPLY_MAX_BYTES - 1; i >= 0; --i) {
    text[i] = 0;
    prv_check(text);
  }
  x4_reply_layout(&layout, "Ok");
  cl_assert(layout.font == &ios_x4_font_text);
  cl_assert_equal_i(layout.count, 1);
  x4_reply_layout(&layout, "");
  cl_assert_equal_i(layout.count, 0);
}
