/* SPDX-License-Identifier: MIT
 * MIT License
 *
 * Copyright (c) 2026 FreeInk
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

// PixelDrive planner. See pixeldrive.h.

#include "pixeldrive.h"

#include <string.h>

// --- in-flight bits at half resolution -------------------------------------
// A flight byte covers two plane bytes: the low nibble the even one, the high
// nibble the odd one. Bit j of a nibble is the pixel pair at bits 2j, 2j + 1.

static uint8_t prv_pairs(uint8_t changed) {
  uint8_t t = (uint8_t)((changed | (changed >> 1)) & 0x55u);
  t = (uint8_t)((t | (t >> 1)) & 0x33u);
  return (uint8_t)((t | (t >> 2)) & 0x0Fu);
}

static uint8_t prv_spread(uint8_t pairs) {
  uint8_t b = (uint8_t)(pairs & 0x0Fu);
  b = (uint8_t)((b | (b << 2)) & 0x33u);
  b = (uint8_t)((b | (b << 1)) & 0x55u);
  return (uint8_t)(b | (b << 1));
}

// --- where the in-flight bits live ------------------------------------------
// Without flight slots, a plane of them. With, a slot per tile that has any:
// `map` holds a tile's slot plus one, 0 for a tile with nothing in flight and
// MAP_WHOLE for one driven whole. The slot numbers still free are stacked
// after the slots.

#define MAP_WHOLE 0xFFu

static uint32_t prv_tile_of(const struct fi_pd *tb, uint32_t x, uint32_t y) {
  return (y / tb->cfg.tile_rows) * tb->tile_w + x / tb->cfg.tile_bytes;
}

static uint8_t *prv_slot(const struct fi_pd *tb, uint32_t slot) {
  return tb->mem.flight + slot * tb->slot_bytes;
}

static uint8_t *prv_free_slots(const struct fi_pd *tb) {
  return tb->mem.flight + (uint32_t)tb->cfg.flight_slots * tb->slot_bytes;
}

// The flight byte of plane byte (x, y) in its tile's slot.
static uint8_t *prv_slot_byte(const struct fi_pd *tb, uint32_t slot, uint32_t x, uint32_t y) {
  const uint32_t s = tb->cfg.flight_scale;
  return prv_slot(tb, slot) + ((y % tb->cfg.tile_rows) / s) * tb->slot_pitch +
         (x % tb->cfg.tile_bytes) / s;
}

// The flight byte of plane byte (x, y) of `tile`, to add pixels to. NULL if
// the tile is driven whole, which it becomes when no slot is left for it.
static uint8_t *prv_flight_byte(struct fi_pd *tb, uint32_t tile, uint32_t x, uint32_t y) {
  const uint32_t s = tb->cfg.flight_scale;
  if (tb->cfg.flight_slots == 0) {
    return &tb->mem.flight[(y / s) * tb->flight_pitch + x / s];
  }
  uint8_t *entry = &tb->mem.map[tile];
  if (*entry == MAP_WHOLE) {
    return NULL;
  }
  if (*entry == 0) {
    if (tb->slots_free == 0) {
      *entry = MAP_WHOLE;
      tb->stats.whole_tiles++;
      return NULL;
    }
    const uint8_t slot = prv_free_slots(tb)[--tb->slots_free];
    memset(prv_slot(tb, slot), 0, tb->slot_bytes);
    *entry = (uint8_t)(slot + 1u);
  }
  return prv_slot_byte(tb, *entry - 1u, x, y);
}

// The in-flight pixels of plane byte (x, y), a bit each.
static uint8_t prv_flight(const struct fi_pd *tb, uint32_t x, uint32_t y) {
  const uint32_t s = tb->cfg.flight_scale;
  uint8_t f;
  if (tb->cfg.flight_slots == 0) {
    f = tb->mem.flight[(y / s) * tb->flight_pitch + x / s];
  } else {
    const uint8_t entry = tb->mem.map[prv_tile_of(tb, x, y)];
    if (entry == MAP_WHOLE) {
      return 0xFFu;
    }
    if (entry == 0) {
      return 0;
    }
    f = *prv_slot_byte(tb, entry - 1u, x, y);
  }
  return s == 1 ? f : prv_spread((uint8_t)(f >> (4u * (x & 1u))));
}

// --- a counter for every pixel ------------------------------------------------
// Four bits a pixel: the low nibble of a byte for the even bit of the plane
// byte's pair. A pixel is in flight exactly while its counter is not 0, and a
// tile's `left` is the largest counter in it.

#define COUNT_MAX 15u

static uint8_t *prv_counts(const struct fi_pd *tb, uint32_t x, uint32_t y) {
  return tb->mem.count + 4u * (y * tb->cfg.width_bytes + x);
}

// A settled pixel that turns is `scans` scans from its new colour. One that
// turns back on its way has only the scans it has had to undo: with `left`
// still to go it had `scans - left`, and that is what it gets back. Every
// pixel then has as much drive one way as the other, however often it turns;
// a full budget for every turn would push the ink of a busy pixel further one
// way than the other, which shows as an image that will not clear.
static uint8_t prv_turn(uint8_t left, uint8_t scans, uint8_t extra) {
  if (left == 0 || left >= scans) {
    return left == 0 ? scans : extra < scans ? extra : scans;
  }
  const unsigned back = (unsigned)(scans - left) + extra;
  return (uint8_t)(back < scans ? back : scans);
}

// The pixels `bits` of plane byte (x, y) turned. Returns those in flight now.
static uint8_t prv_count_turn(struct fi_pd *tb, uint32_t x, uint32_t y, uint8_t bits,
                              uint8_t scans) {
  uint8_t *c = prv_counts(tb, x, y);
  const uint8_t extra = tb->cfg.turn_extra;
  uint8_t live = 0;
  for (unsigned i = 0; i < 4u; i++) {
    if (bits & (1u << (2u * i))) {
      const uint8_t n = prv_turn((uint8_t)(c[i] & 0x0Fu), scans, extra);
      c[i] = (uint8_t)((c[i] & 0xF0u) | n);
      live |= (uint8_t)((n != 0) << (2u * i));
    }
    if (bits & (2u << (2u * i))) {
      const uint8_t n = prv_turn((uint8_t)(c[i] >> 4), scans, extra);
      c[i] = (uint8_t)((c[i] & 0x0Fu) | (n << 4));
      live |= (uint8_t)((n != 0) << (2u * i + 1u));
    }
  }
  return live;
}

// A scan reached the pixels of `tile`. Returns true if any of them landed;
// `most` is the most scans any of them still has to go.
static bool prv_count_tick(struct fi_pd *tb, uint32_t tile, uint8_t *most);

// --- dirty tiles ------------------------------------------------------------

static uint8_t *prv_dirty(const struct fi_pd *tb, enum fi_pd_plane plane) {
  return tb->mem.dirty + (plane == FI_PD_PLANE_OLD ? tb->dirty_stride : 0u);
}

static bool prv_is_dirty(const struct fi_pd *tb, enum fi_pd_plane plane, uint32_t tile) {
  return (prv_dirty(tb, plane)[tile / 8u] >> (tile % 8u)) & 1u;
}

static void prv_mark(struct fi_pd *tb, enum fi_pd_plane plane, uint32_t tile) {
  uint8_t *byte = &prv_dirty(tb, plane)[tile / 8u];
  const uint8_t bit = (uint8_t)(1u << (tile % 8u));
  if (!(*byte & bit)) {
    *byte |= bit;
    tb->pending[plane]++;
  }
}

static void prv_unmark(struct fi_pd *tb, enum fi_pd_plane plane, uint32_t tile) {
  uint8_t *byte = &prv_dirty(tb, plane)[tile / 8u];
  const uint8_t bit = (uint8_t)(1u << (tile % 8u));
  if (*byte & bit) {
    *byte &= (uint8_t)~bit;
    tb->pending[plane]--;
  }
}

// Last plane byte of tile column `tx` and last row of tile row `ty`; the
// tiles at the right and bottom edges may be short.
static uint16_t prv_tile_last_byte(const struct fi_pd *tb, uint32_t tx) {
  const uint32_t end = (tx + 1u) * tb->cfg.tile_bytes;
  return (uint16_t)((end < tb->cfg.width_bytes ? end : tb->cfg.width_bytes) - 1u);
}

static uint16_t prv_tile_last_row(const struct fi_pd *tb, uint32_t ty) {
  const uint32_t end = (ty + 1u) * tb->cfg.tile_rows;
  return (uint16_t)((end < tb->cfg.height ? end : tb->cfg.height) - 1u);
}

// --- setup ------------------------------------------------------------------

bool fi_pd_init(struct fi_pd *tb, const struct fi_pd_config *cfg, const struct fi_pd_buffers *mem) {
  memset(tb, 0, sizeof(*tb));
  const uint8_t s = cfg->flight_scale;
  const uint8_t tw = cfg->tile_bytes;
  const uint8_t tr = cfg->tile_rows;
  if (cfg->width_bytes == 0 || cfg->height == 0 || cfg->budget == 0 || (s != 1 && s != 2) ||
      (tw != 1 && tw != 2 && tw != 4) || (tr != 1 && tr != 2 && tr != 4 && tr != 8 && tr != 16) ||
      tw % s != 0 || tr % s != 0 || mem->flight == NULL || mem->left == NULL ||
      mem->dirty == NULL || cfg->flight_slots == MAP_WHOLE ||
      (cfg->flight_slots != 0 && mem->map == NULL) ||
      (mem->count != NULL && (s != 1 || cfg->flight_slots != 0))) {
    return false;
  }
  tb->cfg = *cfg;
  tb->mem = *mem;
  tb->flight_pitch = (uint16_t)FI_PD_DIV_UP(cfg->width_bytes, s);
  tb->slot_pitch = (uint16_t)(tw / s);
  tb->slot_bytes = (uint16_t)FI_PD_SLOT_BYTES(tw, tr, s);
  tb->tile_w = (uint16_t)FI_PD_DIV_UP(cfg->width_bytes, tw);
  tb->tile_h = (uint16_t)FI_PD_DIV_UP(cfg->height, tr);
  tb->tiles = (uint32_t)tb->tile_w * tb->tile_h;
  tb->dirty_stride = FI_PD_DIV_UP(tb->tiles, 8u);
  return true;
}

void fi_pd_reset(struct fi_pd *tb, const uint8_t *frame, size_t pitch) {
  const uint16_t wb = tb->cfg.width_bytes;
  if (tb->mem.shown != NULL && frame != NULL) {
    for (uint32_t y = 0; y < tb->cfg.height; y++) {
      memcpy(tb->mem.shown + y * wb, frame + y * pitch, wb);
    }
  }
  if (tb->cfg.flight_slots == 0) {
    memset(tb->mem.flight, 0, FI_PD_FLIGHT_BYTES(wb, tb->cfg.height, tb->cfg.flight_scale));
  } else {
    memset(tb->mem.map, 0, tb->tiles);
    for (uint32_t i = 0; i < tb->cfg.flight_slots; i++) {
      prv_free_slots(tb)[i] = (uint8_t)i;
    }
    tb->slots_free = tb->cfg.flight_slots;
  }
  if (tb->mem.count != NULL) {
    memset(tb->mem.count, 0, FI_PD_COUNT_BYTES(wb, tb->cfg.height));
  }
  memset(tb->mem.left, 0, tb->tiles);
  memset(tb->mem.dirty, 0, 2u * tb->dirty_stride);
  tb->active = 0;
  tb->pending[0] = tb->pending[1] = 0;
  tb->hold_left = 0;
  tb->valid = true;
}

void fi_pd_invalidate(struct fi_pd *tb) {
  tb->valid = false;
}

void fi_pd_set_budget(struct fi_pd *tb, uint8_t budget) {
  if (budget != 0) {
    tb->cfg.budget = budget;
  }
}

// --- changes ----------------------------------------------------------------

void fi_pd_note(struct fi_pd *tb, uint16_t y, uint16_t x, const uint8_t *changed,
                const uint8_t *changed_next, size_t len) {
  if (!tb->valid || y >= tb->cfg.height || x >= tb->cfg.width_bytes) {
    return;
  }
  if (len > (size_t)(tb->cfg.width_bytes - x)) {
    len = (size_t)(tb->cfg.width_bytes - x);
  }
  const bool half = tb->cfg.flight_scale == 2;
  const bool has_next = half && (uint32_t)y + 1u < tb->cfg.height;
  const bool counted = tb->mem.count != NULL;
  const uint8_t scans =
      (counted && tb->cfg.budget > COUNT_MAX) ? (uint8_t)COUNT_MAX : tb->cfg.budget;
  const uint32_t tile_row = (uint32_t)(y / tb->cfg.tile_rows) * tb->tile_w;
  bool any = false;

  for (size_t i = 0; i < len; i++) {
    const uint8_t d0 = changed ? changed[i] : 0;
    const uint8_t d1 = (has_next && changed_next) ? changed_next[i] : 0;
    if ((d0 | d1) == 0) {
      continue;
    }
    const uint32_t px = (uint32_t)x + i;
    const uint32_t tile = tile_row + px / tb->cfg.tile_bytes;
    // OLD is NEW with the pixels in flight inverted, so a pixel that turns
    // for the first time leaves OLD as it is: OLD already holds its previous
    // colour. OLD needs rewriting where that does not hold: a pixel that
    // turns back while in flight, or one that joins the flight without
    // turning (the rest of a 2x2 block, or of a tile driven whole).
    uint8_t stale;
    uint8_t *f = prv_flight_byte(tb, tile, px, y);
    if (f == NULL) {
      stale = 1;
    } else if (!half) {
      stale = (uint8_t)(d0 & *f);
      if (counted) {
        // A pixel that has undone all it had lands here, where it started.
        *f = (uint8_t)((*f & ~d0) | prv_count_turn(tb, px, y, d0, scans));
      } else {
        *f |= d0;
      }
    } else {
      const unsigned shift = 4u * (px & 1u);
      const uint8_t before = (uint8_t)((*f >> shift) & 0x0Fu);
      const uint8_t pairs = (uint8_t)(prv_pairs(d0) | prv_pairs(d1));
      const uint8_t joined = prv_spread((uint8_t)(pairs & ~before));
      stale = (uint8_t)(d0 ^ joined);
      if (has_next) {
        stale |= (uint8_t)(d1 ^ joined);
      }
      *f |= (uint8_t)(pairs << shift);
    }
    if (stale) {
      prv_mark(tb, FI_PD_PLANE_OLD, tile);
      tb->stats.restarts++;
    }
    prv_mark(tb, FI_PD_PLANE_NEW, tile);
    if (tb->mem.left[tile] == 0) {
      tb->active++;
    }
    // The other pixels of a counted tile keep the scans they had left.
    if (!counted || tb->mem.left[tile] < scans) {
      tb->mem.left[tile] = scans;
    }
    tb->stats.changed_bytes += (d0 != 0) + (d1 != 0);
    any = true;
  }
  if (any) {
    tb->hold_left = tb->cfg.hold_scans;
  }
}

bool fi_pd_submit(struct fi_pd *tb, const uint8_t *frame, size_t pitch, uint16_t y0, uint16_t y1) {
  if (!tb->valid || tb->mem.shown == NULL || y0 > y1 || y0 >= tb->cfg.height) {
    return false;
  }
  if (y1 >= tb->cfg.height) {
    y1 = (uint16_t)(tb->cfg.height - 1u);
  }
  const uint16_t wb = tb->cfg.width_bytes;
  const uint32_t step = tb->cfg.flight_scale;
  bool any = false;

  for (uint32_t y = y0 - y0 % step; y <= y1; y += step) {
    const uint32_t rows = (step == 2 && y + 1u < tb->cfg.height) ? 2u : 1u;
    bool differ = false;
    for (uint32_t r = 0; r < rows && !differ; r++) {
      differ = memcmp(frame + (y + r) * pitch, tb->mem.shown + (y + r) * wb, wb) != 0;
    }
    if (!differ) {
      continue;
    }
    uint8_t d[2][32];
    for (uint32_t x = 0; x < wb; x += sizeof(d[0])) {
      const uint32_t n = (wb - x < sizeof(d[0])) ? wb - x : (uint32_t)sizeof(d[0]);
      uint8_t seen = 0;
      for (uint32_t r = 0; r < rows; r++) {
        const uint8_t *src = frame + (y + r) * pitch + x;
        uint8_t *shown = tb->mem.shown + (y + r) * wb + x;
        for (uint32_t i = 0; i < n; i++) {
          d[r][i] = (uint8_t)(src[i] ^ shown[i]);
          seen |= d[r][i];
          shown[i] = src[i];
        }
      }
      if (seen) {
        fi_pd_note(tb, (uint16_t)y, (uint16_t)x, d[0], rows == 2 ? d[1] : NULL, n);
        any = true;
      }
    }
  }
  return any;
}

// --- uploads ----------------------------------------------------------------

bool fi_pd_next_write(struct fi_pd *tb, enum fi_pd_plane *plane, struct fi_pd_window *window) {
  if (!tb->valid) {
    return false;
  }
  const enum fi_pd_plane p = tb->pending[FI_PD_PLANE_OLD] ? FI_PD_PLANE_OLD : FI_PD_PLANE_NEW;
  if (tb->pending[p] == 0) {
    return false;
  }
  const uint8_t *bits = prv_dirty(tb, p);
  uint32_t tile = 0;
  for (uint32_t i = 0; i < tb->dirty_stride; i++) {
    if (bits[i] != 0) {
      tile = i * 8u;
      while (!((bits[i] >> (tile % 8u)) & 1u)) {
        tile++;
      }
      break;
    }
  }
  const uint32_t tw = tb->tile_w;
  const uint32_t ty = tile / tw;
  const uint32_t tx = tile % tw;

  // The run of dirty tiles to the right, then every row below with the same
  // run dirty: one address setup for a block of tiles.
  uint32_t x1 = tx;
  while (x1 + 1u < tw && prv_is_dirty(tb, p, ty * tw + x1 + 1u)) {
    x1++;
  }
  uint32_t y1 = ty;
  uint32_t rows_max = tb->cfg.window_rows / tb->cfg.tile_rows;
  if (tb->cfg.window_rows != 0 && rows_max == 0) {
    rows_max = 1;
  }
  while (y1 + 1u < tb->tile_h && (rows_max == 0 || y1 - ty + 1u < rows_max)) {
    bool whole = true;
    for (uint32_t x = tx; x <= x1 && whole; x++) {
      whole = prv_is_dirty(tb, p, (y1 + 1u) * tw + x);
    }
    if (!whole) {
      break;
    }
    y1++;
  }
  for (uint32_t y = ty; y <= y1; y++) {
    for (uint32_t x = tx; x <= x1; x++) {
      prv_unmark(tb, p, y * tw + x);
    }
  }

  *plane = p;
  window->x0 = (uint16_t)(tx * tb->cfg.tile_bytes);
  window->x1 = prv_tile_last_byte(tb, x1);
  window->y0 = (uint16_t)(ty * tb->cfg.tile_rows);
  window->y1 = prv_tile_last_row(tb, y1);
  tb->stats.uploads++;
  tb->stats.upload_bytes +=
      (uint32_t)(window->x1 - window->x0 + 1u) * (uint32_t)(window->y1 - window->y0 + 1u);
  return true;
}

void fi_pd_read(const struct fi_pd *tb, enum fi_pd_plane plane, const uint8_t *frame, size_t pitch,
                const struct fi_pd_window *window, uint8_t *out, size_t out_pitch) {
  if (frame == NULL) {
    frame = tb->mem.shown;
    pitch = tb->cfg.width_bytes;
  }
  const uint32_t len = (uint32_t)(window->x1 - window->x0) + 1u;
  for (uint32_t y = window->y0; y <= window->y1; y++, out += out_pitch) {
    const uint8_t *src = frame + y * pitch + window->x0;
    if (plane == FI_PD_PLANE_NEW) {
      memcpy(out, src, len);
      continue;
    }
    for (uint32_t i = 0; i < len; i++) {
      out[i] = (uint8_t)(src[i] ^ prv_flight(tb, window->x0 + i, y));
    }
  }
}

// --- scans ------------------------------------------------------------------

bool fi_pd_scan_needed(const struct fi_pd *tb) {
  return tb->valid && (tb->active != 0 || tb->hold_left != 0);
}

bool fi_pd_scan_window(const struct fi_pd *tb, struct fi_pd_window *window) {
  if (tb->active == 0) {
    return false;
  }
  uint32_t x0 = tb->tile_w, x1 = 0, y0 = tb->tile_h, y1 = 0;
  const uint8_t *left = tb->mem.left;
  for (uint32_t ty = 0; ty < tb->tile_h; ty++, left += tb->tile_w) {
    for (uint32_t tx = 0; tx < tb->tile_w; tx++) {
      if (left[tx] == 0) {
        continue;
      }
      if (tx < x0)
        x0 = tx;
      if (tx > x1)
        x1 = tx;
      if (ty < y0)
        y0 = ty;
      y1 = ty;
    }
  }
  window->x0 = (uint16_t)(x0 * tb->cfg.tile_bytes);
  window->x1 = prv_tile_last_byte(tb, x1);
  window->y0 = (uint16_t)(y0 * tb->cfg.tile_rows);
  window->y1 = prv_tile_last_row(tb, y1);
  return true;
}

// The tile's pixels stop being driven: OLD returns to NEW.
static void prv_land(struct fi_pd *tb, uint32_t tile) {
  uint8_t any = 0;
  if (tb->cfg.flight_slots != 0) {
    uint8_t *entry = &tb->mem.map[tile];
    if (*entry == MAP_WHOLE) {
      any = 1;
    } else if (*entry != 0) {
      const uint8_t slot = (uint8_t)(*entry - 1u);
      const uint8_t *flight = prv_slot(tb, slot);
      for (uint32_t i = 0; i < tb->slot_bytes; i++) {
        any |= flight[i];
      }
      prv_free_slots(tb)[tb->slots_free++] = slot;
    }
    *entry = 0;
  } else {
    const uint32_t s = tb->cfg.flight_scale;
    const uint32_t ty = tile / tb->tile_w;
    const uint32_t tx = tile % tb->tile_w;
    const uint32_t fx0 = (tx * tb->cfg.tile_bytes) / s;
    const uint32_t fx1 = prv_tile_last_byte(tb, tx) / s;
    const uint32_t fy1 = prv_tile_last_row(tb, ty) / s;
    for (uint32_t fy = (ty * tb->cfg.tile_rows) / s; fy <= fy1; fy++) {
      uint8_t *flight = &tb->mem.flight[fy * tb->flight_pitch];
      for (uint32_t fx = fx0; fx <= fx1; fx++) {
        any |= flight[fx];
        flight[fx] = 0;
        if (tb->mem.count != NULL) {
          memset(prv_counts(tb, fx, fy), 0, 4u);
        }
      }
    }
  }
  if (any) {
    prv_mark(tb, FI_PD_PLANE_OLD, tile);
  }
  tb->mem.left[tile] = 0;
  tb->active--;
}

static bool prv_count_tick(struct fi_pd *tb, uint32_t tile, uint8_t *most) {
  const uint32_t ty = tile / tb->tile_w;
  const uint32_t tx = tile % tb->tile_w;
  const uint32_t x1 = prv_tile_last_byte(tb, tx);
  const uint32_t y1 = prv_tile_last_row(tb, ty);
  bool landed = false;
  for (uint32_t y = ty * tb->cfg.tile_rows; y <= y1; y++) {
    for (uint32_t x = tx * tb->cfg.tile_bytes; x <= x1; x++) {
      uint8_t *f = &tb->mem.flight[y * tb->flight_pitch + x];
      if (*f == 0) {
        continue;
      }
      uint8_t *c = prv_counts(tb, x, y);
      uint8_t still = 0;
      for (unsigned i = 0; i < 4u; i++) {
        uint8_t lo = (uint8_t)(c[i] & 0x0Fu);
        uint8_t hi = (uint8_t)(c[i] >> 4);
        lo = (uint8_t)(lo - (lo != 0));
        hi = (uint8_t)(hi - (hi != 0));
        c[i] = (uint8_t)(lo | (hi << 4));
        if (lo > *most)
          *most = lo;
        if (hi > *most)
          *most = hi;
        still |= (uint8_t)(((lo != 0) | ((hi != 0) << 1)) << (2u * i));
      }
      landed |= still != *f;
      *f = still;
    }
  }
  return landed;
}

void fi_pd_scan_done(struct fi_pd *tb) {
  tb->stats.scans++;
  if (tb->active == 0) {
    if (tb->hold_left != 0) {
      tb->hold_left--;
    }
    return;
  }
  for (uint32_t tile = 0; tile < tb->tiles; tile++) {
    if (tb->mem.left[tile] == 0) {
      continue;
    }
    // RAM the host has not caught up with: the scan drove something else.
    if (prv_is_dirty(tb, FI_PD_PLANE_NEW, tile) || prv_is_dirty(tb, FI_PD_PLANE_OLD, tile)) {
      continue;
    }
    if (tb->mem.count != NULL) {
      // The pixels that landed are held once OLD is NEW at them again.
      uint8_t most = 0;
      if (prv_count_tick(tb, tile, &most)) {
        prv_mark(tb, FI_PD_PLANE_OLD, tile);
      }
      tb->mem.left[tile] = most;
      if (most == 0) {
        tb->active--;
      }
    } else if (tb->mem.left[tile] == 1) {
      prv_land(tb, tile);
    } else {
      tb->mem.left[tile]--;
    }
  }
}

void fi_pd_cancel(struct fi_pd *tb) {
  for (uint32_t tile = 0; tile < tb->tiles && tb->active != 0; tile++) {
    if (tb->mem.left[tile] != 0) {
      prv_land(tb, tile);
    }
  }
  tb->hold_left = 0;
}

void fi_pd_refresh_planes(struct fi_pd *tb) {
  for (uint32_t tile = 0; tile < tb->tiles; tile++) {
    if (tb->mem.left[tile] != 0) {
      prv_mark(tb, FI_PD_PLANE_OLD, tile);
      prv_mark(tb, FI_PD_PLANE_NEW, tile);
    } else if (prv_is_dirty(tb, FI_PD_PLANE_OLD, tile)) {
      prv_mark(tb, FI_PD_PLANE_NEW, tile);
    }
  }
}

bool fi_pd_idle(const struct fi_pd *tb) {
  return tb->valid && tb->active == 0 && tb->hold_left == 0 && tb->pending[0] == 0 &&
         tb->pending[1] == 0;
}
