/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <applib/graphics/reader_viewport.h>
#include <clar.h>

void test_reader_viewport__touch_matches_frame(void) {
  const GSize sizes[] = {GSize(144, 168), GSize(240, 400), GSize(480, 800)};
  for (int i = 0; i < 3; i++) {
    const GSize size = sizes[i];
    int scale = reader_app_scale(size);
    GRect r = reader_app_viewport(size);
    cl_assert_equal_i(3 - i, scale);
    cl_assert_equal_i(480, 2 * r.origin.x + r.size.w);
    cl_assert_equal_i(800, 2 * r.origin.y + r.size.h);
    cl_assert_equal_i(-1, reader_app_coordinate(r.origin.x - 1, r.origin.x, scale));
    cl_assert_equal_i(-2, reader_app_coordinate(r.origin.y - scale - 1, r.origin.y, scale));
    cl_assert_equal_i(size.w - 1,
                      reader_app_coordinate(r.origin.x + r.size.w - 1, r.origin.x, scale));
    cl_assert_equal_i(size.h, reader_app_coordinate(r.origin.y + r.size.h, r.origin.y, scale));
  }
}

void test_reader_viewport__expand(void) {
  for (int scale = 2; scale <= 3; scale++) {
    for (int bits = 0; bits <= 255; bits++) {
      uint32_t result = reader_expand_byte(bits, scale);
      for (int i = 0; i < 8 * scale; i++) {
        cl_assert_equal_i((bits >> (i / scale)) & 1, (result >> i) & 1);
      }
    }
  }
}

void test_reader_viewport__clip(void) {
  const uint8_t source[] = {0xaa, 0x55, 0x00, 0xff};
  for (int left = 0; left <= 32; left++) {
    for (int right = left; right <= 32; right++) {
      uint8_t dest[] = {0x55, 0xaa, 0xff, 0x00};
      reader_copy_row(dest, source, left, right);
      for (int x = 0; x < 32; x++) {
        int bit = (source[x / 8] >> (x % 8)) & 1;
        cl_assert_equal_i(bit ^ (x < left || x >= right), (dest[x / 8] >> (x % 8)) & 1);
      }
    }
  }
}

void test_reader_viewport__control_hitboxes_leave_app_and_gutters_alone(void) {
  const GRect app = reader_app_viewport(GSize(144, 168));
  for (ButtonId button = BUTTON_ID_BACK; button < NUM_BUTTONS; ++button) {
    const GRect r = reader_control_rect(button);
    cl_assert(r.origin.y + r.size.h <= app.origin.y || r.origin.y >= app.origin.y + app.size.h);
    cl_assert_equal_i(button, reader_control_at(r.origin));
    cl_assert_equal_i(
        button, reader_control_at(GPoint(r.origin.x + r.size.w - 1, r.origin.y + r.size.h - 1)));
    cl_assert_equal_i(NUM_BUTTONS, reader_control_at(GPoint(r.origin.x + r.size.w, r.origin.y)));
  }
  cl_assert_equal_i(NUM_BUTTONS, reader_control_at(GPoint(240, 400)));
  cl_assert_equal_i(NUM_BUTTONS, reader_control_at(GPoint(240, 659)));
}

void test_reader_viewport__watch_row_only_updates_changed_pixels_inside_view(void) {
  uint8_t dst[3][60];
  memset(dst, 0xff, sizeof(dst));
  uint8_t src[18];
  memset(src, 0xff, sizeof(src));
  cl_assert(!reader_update_watch_row(&dst[0][3], 60, src));
  src[0] = 0xfe;
  src[17] = 0x7f;
  cl_assert(reader_update_watch_row(&dst[0][3], 60, src));
  for (int y = 0; y < 3; ++y) {
    for (int x = 0; x < 60; ++x) {
      cl_assert_equal_i(x == 3 ? 0xf8 : x == 56 ? 0x1f : 0xff, dst[y][x]);
    }
  }
  cl_assert(!reader_update_watch_row(&dst[0][3], 60, src));
}
