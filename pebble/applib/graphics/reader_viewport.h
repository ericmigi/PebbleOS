/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <string.h>

#include <applib/graphics/gtypes.h>
#include <applib/ui/click.h>

// Keep the original PBW pixel grid and use whole pixels on the 480 x 800 panel.
static inline int reader_app_scale(GSize size) {
  if (size.w == 144 && size.h == 168) {
    return 3;
  }
  return size.w == 240 && size.h == 400 ? 2 : 1;
}

static inline GRect reader_app_viewport(GSize size) {
  const int scale = reader_app_scale(size);
  const int width = size.w * scale;
  const int height = size.h * scale;
  return GRect((480 - width) / 2, (800 - height) / 2, width, height);
}

// Leave the full 432 x 504 watch surface to the app. The reader owns only the margins.
static inline GRect reader_control_rect(ButtonId button) {
  if (button == BUTTON_ID_BACK) {
    return GRect(8, 26, 96, 96);
  }
  return GRect(24 + 148 * (button - BUTTON_ID_UP), 680, 136, 96);
}

static inline ButtonId reader_control_at(GPoint point) {
  for (ButtonId button = BUTTON_ID_BACK; button < NUM_BUTTONS; ++button) {
    const GRect rect = reader_control_rect(button);
    if (point.x >= rect.origin.x && point.x < rect.origin.x + rect.size.w &&
        point.y >= rect.origin.y && point.y < rect.origin.y + rect.size.h) {
      return button;
    }
  }
  return NUM_BUTTONS;
}

// A drag may cross the edge. Round down so a point just outside stays outside.
static inline int16_t reader_app_coordinate(int position, int origin, int scale) {
  const int delta = position - origin;
  return delta < 0 ? -1 - (-1 - delta) / scale : delta / scale;
}

// Expand eight LSB-first pixels into two or three bytes.
static inline uint32_t reader_expand_byte(uint8_t bits, int scale) {
  uint32_t result = 0;
  const unsigned mask = (1U << scale) - 1;
  for (int i = 7; i >= 0; --i) {
    result = (result << scale) | ((bits & (1U << i)) ? mask : 0);
  }
  return result;
}

// Copy [left, right) in a packed, LSB-first row. Preserve adjacent modal pixels.
static inline void reader_copy_row(uint8_t *dest, const uint8_t *row, int left, int right) {
  const int first = (left + 7) / 8, last = right / 8;
  if (last > first) {
    memcpy(dest + first, row + first, last - first);
  }
  for (int x = left; x < right;) {
    if (x == first * 8 && last > first) {
      x = last * 8;
      continue;
    }
    const uint8_t mask = 1U << (x % 8);
    dest[x / 8] = (dest[x / 8] & ~mask) | (row[x / 8] & mask);
    ++x;
  }
}

// A legacy watch row occupies three identical rows. The caller must have a clean
// mirror with no modal or watchface overlay. Compare one row before writing all three.
static inline bool reader_update_watch_row(uint8_t *dst, int pitch, const uint8_t *src) {
  uint8_t expanded[144 * 3 / 8];
  for (int i = 0; i < 144 / 8; ++i) {
    const uint32_t word = reader_expand_byte(src[i], 3);
    expanded[3 * i] = word;
    expanded[3 * i + 1] = word >> 8;
    expanded[3 * i + 2] = word >> 16;
  }
  if (memcmp(dst, expanded, sizeof(expanded)) == 0) {
    return false;
  }
  for (int i = 0; i < 3; ++i) {
    memcpy(dst + i * pitch, expanded, sizeof(expanded));
  }
  return true;
}
