/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#ifdef CONFIG_READER_GREY

#include "reader_row_cache.h"
#include "text_detail.h"

#include <string.h>

#include <pbl/kernel/syscall.h>
#include <pbl/services/compositor/compositor.h>
#include <pbl/system/psram.h>

#include <applib/graphics/framebuffer.h>
#include <applib/graphics/gcontext.h>
#include <applib/ui/menu_cell_layer.h>
#include <process_management/app_manager.h>
#include <process_state/app_state/app_state.h>
#include <shell/system_theme.h>

// The app and modal render separately. Only rows with intermediate ink need backing.
typedef struct {
  const void *frame;
  uint8_t *pixels;
  bool valid[PBL_DISPLAY_HEIGHT];
  unsigned rows;
} ReaderPlane;

static ReaderPlane s_app, s_kernel;
static TextDetailMode s_mode = CONFIG_TEXT_DETAIL_DEFAULT_MODE;
static unsigned s_peak;

#ifdef CONFIG_TOUCH
// Keep only complete binary rows. Hiding the scrollbar draws a fresh antialiased frame.
enum {
  MAX_HEIGHT = 168,
  PITCH = PBL_DISPLAY_WIDTH / 8
};
typedef struct {
  uint8_t bits[MAX_HEIGHT * PITCH];
} RowImage;
static RowImage *s_rows;
static ReaderRowKey s_keys[READER_CACHE_ROWS];
static uint32_t s_generation;
static bool s_moving;

bool reader_apps_header(GContext *ctx, int light_level, bool restore) {
  static uint8_t *bits;
  static uint32_t generation;
  static int cached_light_level;
  const int bytes = READER_MENU_HEADER_HEIGHT * PITCH;
  GBitmap *bitmap = graphics_context_get_bitmap(ctx);
  if (!s_app.frame || bitmap->addr != s_app.frame || bitmap->row_size_bytes != PITCH ||
      ctx->draw_state.drawing_box.origin.y || ctx->draw_state.clip_box.origin.y ||
      ctx->draw_state.clip_box.size.h < READER_MENU_HEADER_HEIGHT ||
      ctx->draw_state.clip_box.size.w != PBL_DISPLAY_WIDTH) {
    return false;
  }
  if (restore) {
    if (!bits || generation + 1 != s_generation || cached_light_level != light_level) {
      return false;
    }
    memcpy(bitmap->addr, bits, bytes);
  } else {
    if (!bits) {
      bits = pbl_psram_alloc(bytes);
    }
    if (!bits) {
      return false;
    }
    memcpy(bits, bitmap->addr, bytes);
    cached_light_level = light_level;
  }
  generation = s_generation;
  return true;
}

bool reader_menu_in_motion(void) {
  return s_moving;
}

uint8_t *reader_menu_scratch(GContext *ctx, const void *menu, uint32_t index) {
  GBitmap *bitmap = graphics_context_get_bitmap(ctx);
  GRect box = ctx->draw_state.drawing_box;
  GRect clip = ctx->draw_state.clip_box;
  if (!s_rows || !s_app.frame || bitmap->addr != s_app.frame || bitmap->row_size_bytes != PITCH ||
      box.origin.x || box.size.w != PBL_DISPLAY_WIDTH || box.size.h > MAX_HEIGHT || clip.origin.x ||
      clip.size.w != PBL_DISPLAY_WIDTH || clip.size.h <= 0 || clip.origin.y < 0 ||
      grect_get_max_y(&clip) > PBL_DISPLAY_HEIGHT || clip.origin.y < box.origin.y ||
      grect_get_max_y(&clip) > grect_get_max_y(&box)) {
    return nullptr;
  }
  const unsigned slot = reader_row_slot(s_keys, menu, index, s_generation);
  // Reserve this slot until ReaderRowSaveScratch publishes the complete image.
  s_keys[slot] = (ReaderRowKey){.menu = menu, .index = index, .generation = s_generation};
  return s_rows[slot].bits;
}

// Thin strokes have little contrast during a short scan. Widen only the moving
// copy by one pixel, so repeated restores never grow glyphs in the cache.
static void prv_copy_moving_rows(uint8_t *dest, const uint8_t *src, int height) {
  static_assert(PITCH % sizeof(uint32_t) == 0);
  const uint32_t invert = system_theme_is_dark_mode() ? 0 : UINT32_MAX;
  for (int y = 0; y < height; y++) {
    uint32_t carry = 0;
    for (int x = 0; x < PITCH; x += 4) {
      uint32_t bits;
      memcpy(&bits, src, 4);
      bits ^= invert;
      uint32_t widened = (bits | (bits << 1) | carry) ^ invert;
      carry = bits >> 31;
      memcpy(dest, &widened, 4);
      src += 4;
      dest += 4;
    }
  }
}

bool reader_menu_row(GContext *ctx, const void *menu, uint32_t index, ReaderRowOp op) {
  GBitmap *bitmap = graphics_context_get_bitmap(ctx);
  GRect box = ctx->draw_state.drawing_box;
  GRect clip = ctx->draw_state.clip_box;
  if (!s_rows || !s_app.frame || bitmap->addr != s_app.frame || bitmap->row_size_bytes != PITCH ||
      clip.origin.x || clip.size.w != PBL_DISPLAY_WIDTH || clip.origin.y < 0 ||
      grect_get_max_y(&clip) > PBL_DISPLAY_HEIGHT || clip.size.h <= 0 || box.size.h > MAX_HEIGHT ||
      clip.origin.y < box.origin.y || grect_get_max_y(&clip) > grect_get_max_y(&box)) {
    return false;
  }
  const unsigned slot = reader_row_slot(s_keys, menu, index, s_generation);
  ReaderRowKey *row = &s_keys[slot];
  uint8_t *dest = (uint8_t *)bitmap->addr + clip.origin.y * PITCH;
  if (op == ReaderRowRestore) {
    if (row->menu != menu || row->index != index || row->height != box.size.h ||
        row->generation + 1 != s_generation) {
      return false;
    }
  } else {
    if (op != ReaderRowSaveScratch) {
      if (clip.size.h != box.size.h) {
        return false;
      }
      memcpy(s_rows[slot].bits, dest, clip.size.h * PITCH);
    }
    row->menu = menu;
    row->index = index;
    row->height = box.size.h;
  }
  if (op != ReaderRowSave) {
    prv_copy_moving_rows(dest, s_rows[slot].bits + (clip.origin.y - box.origin.y) * PITCH,
                         clip.size.h);
    graphics_context_mark_dirty_rect(ctx, clip);
    s_moving = true;
  }
  row->generation = s_generation;
  return true;
}
#endif

void reader_grey_init(void) {
  const size_t bytes = PBL_DISPLAY_WIDTH * PBL_DISPLAY_HEIGHT;
  uint8_t *planes = pbl_psram_alloc(2 * bytes);
  if (planes) {
    s_app.pixels = planes;
    s_kernel.pixels = planes + bytes;
    s_kernel.frame = compositor_get_framebuffer()->buffer;
#ifdef CONFIG_TOUCH
    s_rows = pbl_psram_alloc(READER_CACHE_ROWS * sizeof(*s_rows));
    memset(s_keys, 0, sizeof(s_keys));
#endif
  }
}

static void prv_reset(ReaderPlane *plane) {
  memset(plane->valid, 0, sizeof(plane->valid));
  plane->rows = 0;
}

void text_detail_app_unload(void) {
#ifdef CONFIG_TOUCH
  s_generation += 2;
  s_moving = false;
#endif
  s_app.frame = nullptr;
  prv_reset(&s_app);
}

void text_detail_kernel_frame_begin(bool app_hidden) {
  prv_reset(&s_kernel);
  if (app_hidden) {
    prv_reset(&s_app);
  }
}

PBL_SYSCALL(void, sys_text_detail_app_frame_begin) {
  const PebbleProcessMd *md = app_manager_get_current_app_md();
  GSize size;
  app_manager_get_framebuffer_size(&size);
  if (md && !md->is_unprivileged && size.w == PBL_DISPLAY_WIDTH && size.h == PBL_DISPLAY_HEIGHT) {
    prv_reset(&s_app);
#ifdef CONFIG_TOUCH
    s_generation++;
    s_moving = false;
#endif
    s_app.frame = app_state_get_framebuffer()->buffer;
  }
}

uint8_t *reader_grey_row(const GBitmap *dest, int y, bool drawing_grey) {
  if ((unsigned)y >= PBL_DISPLAY_HEIGHT || dest->bounds.size.w != PBL_DISPLAY_WIDTH ||
      dest->bounds.size.h != PBL_DISPLAY_HEIGHT || !dest->addr) {
    return nullptr;
  }
  ReaderPlane *plane = dest->addr == s_kernel.frame ? &s_kernel : &s_app;
  if (dest->addr != plane->frame || !plane->pixels) {
    return nullptr;
  }
  uint8_t *row = plane->pixels + y * PBL_DISPLAY_WIDTH;
  if (!plane->valid[y]) {
    if (!drawing_grey) {
      return nullptr;
    }
    memset(row, 0, PBL_DISPLAY_WIDTH);
    plane->valid[y] = true;
    plane->rows++;
    if (s_app.rows + s_kernel.rows > s_peak) {
      s_peak = s_app.rows + s_kernel.rows;
    }
  }
  return row;
}

bool text_detail_row(const TextDetailFrame *frame, uint16_t y, const uint8_t *fb_row,
                     uint8_t *cells) {
  if (!frame->grey || y >= PBL_DISPLAY_HEIGHT || (!s_app.valid[y] && !s_kernel.valid[y])) {
    return false;
  }
  const bool modal = y >= frame->modal.origin.y && y < grect_get_max_y(&frame->modal);
  memset(cells, 0, PBL_DISPLAY_WIDTH / 4);
  bool any = false;
  for (int x = 0; x < PBL_DISPLAY_WIDTH; ++x) {
    const bool covered = modal && x >= frame->modal.origin.x && x < grect_get_max_x(&frame->modal);
    const ReaderPlane *plane = frame->app && !covered ? &s_app : &s_kernel;
    if (!plane->valid[y]) {
      continue;
    }
    const uint8_t ink = plane->pixels[y * PBL_DISPLAY_WIDTH + x];
    // Keep opaque text or icons painted over a grey background.
    const bool paper = (fb_row[x / 8] & (1U << (x % 8))) != 0;
    if (ink && (ink == 1) == paper) {
      cells[x / 4] |= ink << (2 * (x % 4));
      any = true;
    }
  }
  return any;
}

bool text_detail_wants_grey(void) {
  return (s_mode == TextDetailModeGrey || s_mode == TextDetailModeSubpixelGrey) &&
         (s_app.rows || s_kernel.rows);
}

TextDetailMode text_detail_get_mode(void) {
  return s_mode;
}

void text_detail_set_mode(TextDetailMode mode) {
  if (mode < TextDetailModeCount) {
    s_mode = mode;
  }
}

void text_detail_get_stats(uint32_t *used, uint32_t *peak, uint32_t *dropped) {
  *used = s_app.rows + s_kernel.rows;
  *peak = s_peak;
  *dropped = 0;
}
#endif
