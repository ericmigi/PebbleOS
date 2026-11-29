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

#pragma once

// PixelDrive: the planner. The same code as the FreeInk SDK's, kept here so the
// firmware builds without it.
//
// An ordinary refresh runs one complete waveform for the whole update, so a
// panel shows two or three images a second. PixelDrive gives each pixel a
// drive of its own instead:
//
//   - the controller runs a waveform of a frame or two in which a pixel whose
//     two RAM planes are equal is held (no voltage) and a pixel whose planes
//     differ is driven towards the new plane;
//   - a pixel that changes is driven for `budget` consecutive scans and then
//     held; a pixel that changes again restarts its budget; a pixel that never
//     changes is never driven;
//   - the analog supply stays on between scans, and only the RAM that changed
//     is uploaded.
//
// This file is the part no controller cares about. It tracks which pixels are
// on their way and, per tile, how many scans are left, and tells the host
// which windows of the two planes to upload before each scan. The scans
// themselves are pixeldrive_panel.h, one sequence per controller family.
//
// Plain C with no dependencies. The caller supplies all memory; nothing is
// allocated.
//
// Planes are 1 bit per pixel, `width_bytes` bytes a row. The planner never
// depends on the bit order inside a byte, so any packing works as long as the
// frames given to it and the planes read back from it use the same one.
//
// Memory, for a 480 x 800 plane:
//   the same with a scan counter for every pixel: 294 KB
//   flight_scale 1, tiles of 1 byte x 8 rows, with a frame copy: 102 KB
//   flight_scale 2, tiles of 2 bytes x 16 rows, host keeps the frame: 14 KB
//   the same with flight kept for 254 tiles at a time: 5.7 KB
//
// The planner is not reentrant. A host that reports changes from one thread
// and scans from another serializes the calls, and holds the same lock while
// it changes the frame it later hands to fi_pd_read().

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// NEW holds the target image; OLD differs from NEW exactly at the pixels to
// drive. (UC81xx: DTM2 0x13 / DTM1 0x10. SSD16xx: BW RAM 0x24 / RED RAM 0x26.)
enum fi_pd_plane {
  FI_PD_PLANE_NEW = 0,
  FI_PD_PLANE_OLD = 1
};

// A rectangle of plane bytes: columns x0..x1 of rows y0..y1, all inclusive.
struct fi_pd_window {
  uint16_t x0;
  uint16_t x1;
  uint16_t y0;
  uint16_t y1;
};

struct fi_pd_config {
  uint16_t width_bytes;
  uint16_t height;
  // Pixels per in-flight bit, in each direction: 1 or 2. At 2 the four pixels
  // of a 2x2 block (bit pairs 0-1, 2-3, 4-5, 6-7 of a byte, on an even and the
  // next odd row) are driven together, towards their own colours: exact for
  // an image drawn at half the panel's resolution, and a quarter the memory.
  uint8_t flight_scale;
  // Tile size: plane bytes across (1, 2 or 4) and rows down (1, 2, 4, 8 or
  // 16), both multiples of flight_scale. The pixels of a tile share a scan
  // counter, so a change restarts every in-flight pixel of its tile: smaller
  // tiles cost memory and keep the drive of a slow edge closer to the budget.
  // With a `count` buffer each pixel has a counter of its own instead, and
  // the tile is only the unit of upload.
  // Upload windows are whole tiles; rows of 8 or 16 keep them byte-aligned
  // on a panel mounted a quarter turn.
  uint8_t tile_bytes;
  uint8_t tile_rows;
  // Scans a changed pixel is driven for, 1..255; 1..15 with a `count` buffer.
  uint8_t budget;
  // Scans with every pixel held, sent after the last drive scan, for
  // controllers whose waveform should end on a hold. 0 for none.
  uint8_t hold_scans;
  // Most rows an upload window spans, for a host that stages a window in a
  // fixed buffer; rounded down to whole tiles. 0 for no limit.
  uint16_t window_rows;
  // 0 keeps an in-flight bit for every pixel of the plane. 1..254 keeps them
  // for that many tiles at a time instead, a slot each, which is all the
  // memory a small animation needs. A tile that changes while every slot is
  // taken is driven whole, each pixel towards its own colour, until it lands:
  // more drive than its changed pixels needed, and still the right image.
  uint8_t flight_slots;
  // With a `count` buffer: scans a pixel that turns back on its way gets on
  // top of the scans it has had to undo, up to a full budget. 0 is as much
  // drive one way as the other, which ink does not quite follow: it returns
  // less readily than it left. A full budget for every turn leaves a busy
  // pixel pushed further one way than the other, which shows as an image
  // that fades back after it was cleared.
  uint8_t turn_extra;
};

#define FI_PD_DIV_UP(n, d) (((uint32_t)(n) + (uint32_t)(d) - 1u) / (uint32_t)(d))
// Bytes of the `flight` buffer without flight_slots.
#define FI_PD_FLIGHT_BYTES(width_bytes, height, scale) \
  (FI_PD_DIV_UP(width_bytes, scale) * FI_PD_DIV_UP(height, scale))
// Bytes of the `flight` buffer with `slots` flight_slots, and of the `map`
// buffer that then says which slot a tile has.
#define FI_PD_SLOT_BYTES(tile_bytes, tile_rows, scale) \
  (((uint32_t)(tile_bytes) / (scale)) * ((tile_rows) / (scale)))
#define FI_PD_POOL_BYTES(slots, tile_bytes, tile_rows, scale) \
  ((uint32_t)(slots) * (FI_PD_SLOT_BYTES(tile_bytes, tile_rows, scale) + 1u))
#define FI_PD_MAP_BYTES(width_bytes, height, tile_bytes, tile_rows) \
  FI_PD_TILE_BYTES(width_bytes, height, tile_bytes, tile_rows)
// Bytes of the `left` buffer.
#define FI_PD_TILE_BYTES(width_bytes, height, tile_bytes, tile_rows) \
  (FI_PD_DIV_UP(width_bytes, tile_bytes) * FI_PD_DIV_UP(height, tile_rows))
// Bytes of the `dirty` buffer.
#define FI_PD_DIRTY_BYTES(width_bytes, height, tile_bytes, tile_rows) \
  (2u * FI_PD_DIV_UP(FI_PD_TILE_BYTES(width_bytes, height, tile_bytes, tile_rows), 8u))
// Bytes of the optional `count` buffer.
#define FI_PD_COUNT_BYTES(width_bytes, height) (4u * (uint32_t)(width_bytes) * (uint32_t)(height))
// Bytes of the optional `shown` buffer.
#define FI_PD_PLANE_BYTES(width_bytes, height) ((uint32_t)(width_bytes) * (uint32_t)(height))

struct fi_pd_buffers {
  // FI_PD_FLIGHT_BYTES, or FI_PD_POOL_BYTES with flight_slots: 1 where OLD
  // differs from NEW
  uint8_t *flight;
  uint8_t *left;  // FI_PD_TILE_BYTES: scans left, per tile
  uint8_t *dirty; // FI_PD_DIRTY_BYTES: tiles to upload, a bit per plane
  uint8_t *map;   // FI_PD_MAP_BYTES with flight_slots, else unused
  // FI_PD_PLANE_BYTES, or NULL: a copy of the target, for fi_pd_submit().
  // Without it the host keeps the target itself and reports what changes
  // with fi_pd_note().
  uint8_t *shown;
  // FI_PD_COUNT_BYTES, or NULL: scans left for every pixel, four bits each,
  // so a change touches the drive of the pixels that turned and of no other,
  // and a pixel that turns back on its way gets only the scans it has had to
  // undo, not a full budget: as much drive one way as the other. Needs flight_scale 1 and no
  // flight_slots. Without it the pixels of a tile share the tile's counter.
  uint8_t *count;
};

struct fi_pd_stats {
  uint32_t scans;         // fi_pd_scan_done() calls
  uint32_t changed_bytes; // plane bytes reported changed
  uint32_t restarts;      // changes that needed OLD rewritten
  uint32_t uploads;       // windows handed out by fi_pd_next_write()
  uint32_t upload_bytes;  // plane bytes in them
  uint32_t whole_tiles;   // tiles driven whole for want of a flight slot
};

struct fi_pd {
  struct fi_pd_config cfg;
  struct fi_pd_buffers mem;
  uint16_t flight_pitch; // bytes per row of the flight buffer
  uint16_t tile_w;       // tiles across
  uint16_t tile_h;       // tiles down
  uint32_t tiles;
  uint32_t dirty_stride; // bytes of one plane's dirty bitmap
  uint32_t active;       // tiles with scans left
  uint16_t slot_bytes;   // flight bytes of a tile
  uint16_t slot_pitch;   // flight bytes of a tile row
  uint8_t slots_free;
  uint32_t pending[2]; // dirty tiles, per plane
  uint8_t hold_left;
  bool valid; // the state agrees with the controller
  struct fi_pd_stats stats;
};

// Bind `tb` to its configuration and memory. The state is invalid until
// fi_pd_reset(). Returns false for a configuration it cannot serve.
bool fi_pd_init(struct fi_pd *tb, const struct fi_pd_config *cfg, const struct fi_pd_buffers *mem);

// The panel shows the target and both controller planes hold it: nothing in
// flight, nothing to upload. With a `shown` buffer, `frame` (rows `pitch`
// bytes apart) is that target; without, `frame` is ignored.
void fi_pd_reset(struct fi_pd *tb, const uint8_t *frame, size_t pitch);

// The controller no longer matches the state: a failed transfer, or another
// refresh path used the panel. fi_pd_reset() makes it valid again.
void fi_pd_invalidate(struct fi_pd *tb);
static inline bool fi_pd_valid(const struct fi_pd *tb) {
  return tb->valid;
}

// Budget of the changes that follow.
void fi_pd_set_budget(struct fi_pd *tb, uint8_t budget);

// `len` bytes from column `x` of row `y` changed: `changed` has a 1 for every
// pixel that turned. For flight_scale 2, `y` is even and `changed_next` is the
// same for row y + 1; either may be NULL for a row that did not change. The
// host's frame already holds the new pixels.
void fi_pd_note(struct fi_pd *tb, uint16_t y, uint16_t x, const uint8_t *changed,
                const uint8_t *changed_next, size_t len);

// With a `shown` buffer: take rows y0..y1 of `frame` as the new target and
// note what changed. Returns true if anything did.
bool fi_pd_submit(struct fi_pd *tb, const uint8_t *frame, size_t pitch, uint16_t y0, uint16_t y1);

// Next window to upload before the coming scan, or false when the controller
// is up to date. OLD windows come first: they are what stops a finished
// pixel's drive. A host short on time may scan before it has uploaded them
// all; tiles still waiting keep their scans.
bool fi_pd_next_write(struct fi_pd *tb, enum fi_pd_plane *plane, struct fi_pd_window *window);

// Copy the bytes of `window` of a plane to `out`, rows `out_pitch` apart, the
// window's first byte first. `frame` is the current target, rows `pitch`
// apart; NULL reads the `shown` buffer.
void fi_pd_read(const struct fi_pd *tb, enum fi_pd_plane plane, const uint8_t *frame, size_t pitch,
                const struct fi_pd_window *window, uint8_t *out, size_t out_pitch);

// True while a scan is due: pixels are in flight, or hold scans remain.
bool fi_pd_scan_needed(const struct fi_pd *tb);

// Bounding window of the tiles in flight, for controllers that scan a
// partial window. False when nothing is in flight (a hold scan).
bool fi_pd_scan_window(const struct fi_pd *tb, struct fi_pd_window *window);

// A scan reached the panel. Counts it against the tiles whose RAM was up to
// date, and queues the OLD windows of the tiles that finished.
void fi_pd_scan_done(struct fi_pd *tb);

// Stop driving: every pixel in flight is queued to be held where it is. The
// host uploads the windows that follow; no scan is needed afterwards.
void fi_pd_cancel(struct fi_pd *tb);

// For controllers that may copy or swap their planes when a scan ends: queue
// both planes of every tile in flight, and of every tile whose OLD is queued,
// to be written again before the next scan.
void fi_pd_refresh_planes(struct fi_pd *tb);

// Nothing in flight, nothing to upload, no hold scan due: both planes hold the
// target and the host may power the panel down or use another refresh.
bool fi_pd_idle(const struct fi_pd *tb);

#ifdef __cplusplus
}
#endif
