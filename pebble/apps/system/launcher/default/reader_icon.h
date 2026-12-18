/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <string.h>

#include <applib/graphics/graphics_private.h>

// Reserve a common column for system icons (25 px) and legacy app icons (28 px).
#define READER_ICON_SIZE 56

typedef struct {
  GBitmap bitmap;
  _Alignas(4) uint8_t pixels[READER_ICON_SIZE * ((READER_ICON_SIZE + 3) / 4)];
} ReaderIcon;

// Double packed pixels in a temporary bitmap, keeping the reel's palette and alpha.
static inline bool reader_icon_double(const GBitmap *src, ReaderIcon *icon) {
  const GSize size = src->bounds.size;
  const GBitmapFormat format = gbitmap_get_format(src);
  if (!src->addr || size.w <= 0 || size.h <= 0 || size.w > READER_ICON_SIZE / 2 ||
      size.h > READER_ICON_SIZE / 2 || src->bounds.origin.x || src->bounds.origin.y ||
      (format != GBitmapFormat1Bit && format != GBitmapFormat1BitPalette &&
       format != GBitmapFormat2BitPalette)) {
    return false;
  }

  GBitmap *dst = &icon->bitmap;
  uint8_t *pixels = icon->pixels;
  *dst = *src;
  dst->bounds.size = GSize(size.w * 2, size.h * 2);
  dst->addr = pixels;
  const int stride = gbitmap_format_get_row_size_bytes(dst->bounds.size.w, format);
  if ((size_t)stride * dst->bounds.size.h > sizeof(icon->pixels) ||
      stride > 2 * src->row_size_bytes) {
    return false;
  }
  dst->row_size_bytes = stride;
  for (int y = 0; y < size.h; y++) {
    const uint8_t *row = (const uint8_t *)src->addr + y * src->row_size_bytes;
    uint8_t *out = pixels + 2 * y * stride;
    for (int i = 0; i < stride; ++i) {
      const uint8_t byte = row[i / 2];
      if (format == GBitmapFormat2BitPalette) {
        const uint8_t pair = (i & 1) ? byte & 15 : byte >> 4;
        out[i] = (pair >> 2) * 0x50 | (pair & 3) * 0x05;
      } else {
        const bool high = (format == GBitmapFormat1Bit) ? (i & 1) : !(i & 1);
        out[i] = graphics_private_double_bits16(high ? byte >> 4 : byte & 15);
      }
    }
    memcpy(out + stride, out, stride);
  }
  return true;
}
