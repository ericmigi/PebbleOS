/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include "ios_font_x4pro.h"

#include <stdbool.h>
#include <stdint.h>

// Leave the notification header and sender visible above the expanded keyboard.
#define X4_REPLY_MAX_LINES  9
#define X4_REPLY_MAX_BYTES  160
#define X4_REPLY_LINE_WIDTH 380

typedef struct {
  const ios_x4_font_t *font;
  uint8_t count;
  uint8_t end[X4_REPLY_MAX_LINES];
} X4ReplyLayout;

static inline int x4_reply_advance(const ios_x4_font_t *font, char ch) {
  return ch >= 32 && ch <= 126 ? font->glyphs[ch - 32].adv : 0;
}

static inline bool x4_reply_wrap(X4ReplyLayout *layout, const char *text, const ios_x4_font_t *font,
                                 unsigned limit, bool words) {
  layout->font = font;
  layout->count = 0;
  unsigned start = 0;
  while (text[start] && layout->count < limit) {
    unsigned end = start;
    unsigned space = start;
    int width = 0;
    while (text[end]) {
      width += x4_reply_advance(font, text[end]);
      if (width > X4_REPLY_LINE_WIDTH) {
        if (words && space > start) {
          end = space;
        }
        break;
      }
      if (text[end++] == ' ') {
        space = end;
      }
    }
    layout->end[layout->count++] = end;
    start = end;
  }
  return !text[start];
}

static inline void x4_reply_layout(X4ReplyLayout *layout, const char *text) {
  if (x4_reply_wrap(layout, text, &ios_x4_font_text, 7, true) ||
      x4_reply_wrap(layout, text, &ios_x4_font_title, X4_REPLY_MAX_LINES, true)) {
    return;
  }
  // At 21 pixels per widest glyph, nine lines always fit all 160 ASCII characters.
  x4_reply_wrap(layout, text, &ios_x4_font_title, X4_REPLY_MAX_LINES, false);
}

static inline int x4_reply_line_height(const X4ReplyLayout *layout) {
  return layout->font == &ios_x4_font_text ? 36 : 28;
}
