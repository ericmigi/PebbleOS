/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <apps/system/launcher/default/reader_icon.h>
#include <clar.h>

void test_reader_icon__bit_order(void) {
  uint8_t data[4] = {0x1b};
  GBitmap bitmap = {.addr = data, .row_size_bytes = 4, .bounds = GRect(0, 0, 8, 1)};
  ReaderIcon icon;
  bitmap.info.version = GBITMAP_VERSION_CURRENT;
  bitmap.info.format = GBitmapFormat1Bit;
  cl_assert(reader_icon_double(&bitmap, &icon));
  cl_assert_equal_i(0xcf, icon.pixels[0]);
  cl_assert_equal_i(0x03, icon.pixels[1]);
  cl_assert_equal_i(4, icon.bitmap.row_size_bytes);

  bitmap.info.format = GBitmapFormat1BitPalette;
  cl_assert(reader_icon_double(&bitmap, &icon));
  cl_assert_equal_i(0x03, icon.pixels[0]);
  cl_assert_equal_i(0xcf, icon.pixels[1]);

  bitmap.info.format = GBitmapFormat2BitPalette;
  bitmap.bounds.size.w = 4;
  cl_assert(reader_icon_double(&bitmap, &icon));
  cl_assert_equal_i(0x05, icon.pixels[0]);
  cl_assert_equal_i(0xaf, icon.pixels[1]);
  cl_assert_equal_i(0, memcmp(icon.pixels, icon.pixels + 2, 2));
  cl_assert_equal_i(0x1b, data[0]);
}

void test_reader_icon__max_size(void) {
  uint8_t data[28 * 7] = {0};
  data[sizeof(data) - 1] = 3;
  GBitmap bitmap = {.addr = data, .row_size_bytes = 7, .bounds = GRect(0, 0, 28, 28)};
  bitmap.info.format = GBitmapFormat2BitPalette;
  ReaderIcon icon;
  bitmap.info.version = GBITMAP_VERSION_CURRENT;
  cl_assert(reader_icon_double(&bitmap, &icon));
  cl_assert_equal_i(56, icon.bitmap.bounds.size.h);
  cl_assert_equal_i(56, icon.bitmap.bounds.size.w);
  cl_assert_equal_i(0x0f, icon.pixels[sizeof(icon.pixels) - 1]);
  bitmap.bounds.size.w++;
  cl_assert(!reader_icon_double(&bitmap, &icon));
  bitmap.bounds.size.w--;
  bitmap.row_size_bytes--;
  cl_assert(!reader_icon_double(&bitmap, &icon));
}
