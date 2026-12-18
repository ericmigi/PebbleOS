/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "epd_fast_plan.h"
#include "uc8279_fast_drive.h"

#include <string.h>

#include <clar.h>

#define TW 32U
#define TH 16U

static void prv_drive_until_idle(struct epd_fast_plan *p, unsigned *scans_out,
                                 unsigned *pairs_out) {
  unsigned scans = 0U, pairs = 0U;
  uint8_t blk[EPD_FAST_MONO_BYTES(TW, TH)];
  uint8_t wht[EPD_FAST_MONO_BYTES(TW, TH)];
  while (epd_fast_plan_busy(p) && scans < 100U) {
    uint16_t f0 = 0, f1 = 0;
    const uint32_t d = epd_fast_plan_scan_bounds(p, false, &f0, &f1);
    epd_fast_plan_emit_band(p, 0U, TH, false, blk, wht);
    for (unsigned i = 0; i < sizeof(blk); ++i) {
      /* Black and white masks must never overlap on any pixel. */
      cl_assert_equal_i(blk[i] & wht[i], 0);
    }
    const bool follow = p->cfg.pair_hold && d != 0U;
    if (follow) {
      epd_fast_plan_emit_band(p, 0U, TH, true, blk, wht);
      for (unsigned i = 0; i < sizeof(blk); ++i) {
        cl_assert_equal_i(blk[i] & wht[i], 0);
      }
      pairs++;
    }
    epd_fast_plan_commit(p, d != 0U, follow);
    scans++;
  }
  cl_assert(!epd_fast_plan_busy(p));
  if (scans_out)
    *scans_out = scans;
  if (pairs_out)
    *pairs_out = pairs;
}

void test_epd_fast_plan__argb2222_quantize(void) {
  /* Pebble standard 4 grayscale ARGB2222 colors map cleanly to K, D, L, W. */
  cl_assert_equal_i(epd_fast_argb2222_to_shade(0xC0U), 0); /* Black */
  cl_assert_equal_i(epd_fast_argb2222_to_shade(0xD5U), 1); /* DarkGray */
  cl_assert_equal_i(epd_fast_argb2222_to_shade(0xEAU), 2); /* LightGray */
  cl_assert_equal_i(epd_fast_argb2222_to_shade(0xFFU), 3); /* White */
}

void test_epd_fast_plan__reader_binary_and_grey_share_a_target(void) {
  static uint8_t target[EPD_FAST_GRAY2BPP_BYTES(TW, TH)];
  static epd_fast_pixel_t pixels[TW * TH];
  static uint8_t active[EPD_FAST_MONO_BYTES(TW, TH)];
  struct epd_fast_plan plan;
  const struct epd_fast_plan_buffers mem =
      {.target = target, .pixels = pixels, .active = active, .mono_counts = (uint8_t *)pixels};
  cl_assert(epd_fast_plan_init(&plan, EPD_FAST_PLAN_GRAY_FULL, TW, TH, 0U, nullptr, &mem));

  uint8_t binary[TW / 8] = {0x81, 0x55, 0xAA, 0xFE};
  uint8_t packed[TW / 4];
  epd_fast_plan_expand_row(binary, packed, sizeof(binary));
  for (int y = 0; y < TH; ++y) {
    epd_fast_plan_store_row_2bpp(&plan, y, packed);
  }
  // White to light grey and black to dark grey preserve the binary silhouette.
  packed[0] = 2 | (1 << 2);
  epd_fast_plan_store_row_2bpp(&plan, 3, packed);
  uint8_t exported[TW / 8];
  epd_fast_plan_emit_binary_band(&plan, 3, 1, exported);
  cl_assert_equal_i(memcmp(exported, binary, sizeof(binary)), 0);
  epd_fast_plan_seed_from_target(&plan);
  cl_assert_equal_i(plan.pending, 2);
  prv_drive_until_idle(&plan, nullptr, nullptr);
  cl_assert_equal_i(epd_fast_plan_submit_row_2bpp(&plan, 3, packed), 0);
  epd_fast_plan_begin_motion(&plan);
  cl_assert_equal_i(plan.pending, 2);
  cl_assert_equal_i(plan.mono_y0, 3);
  cl_assert_equal_i(plan.mono_y1, 3);
  cl_assert_equal_i(epd_fast_plan_submit_row_1bpp(&plan, 3, binary), 0);
  uint8_t black[TW / 8], white[TW / 8];
  epd_fast_plan_emit_band(&plan, 3, 1, false, black, white);
  cl_assert_equal_i(black[0], 0x40);
  cl_assert_equal_i(white[0], 0x80);
  prv_drive_until_idle(&plan, nullptr, nullptr);
}

void test_epd_fast_plan__reader_motion_drives_only_gray_or_changed_pixels(void) {
  static uint8_t target[EPD_FAST_GRAY2BPP_BYTES(TW, TH)];
  static epd_fast_pixel_t pixels[TW * TH];
  static uint8_t active[EPD_FAST_MONO_BYTES(TW, TH)];
  struct epd_fast_plan p;
  const struct epd_fast_plan_buffers mem =
      {.target = target, .pixels = pixels, .active = active, .mono_counts = (uint8_t *)pixels};
  struct epd_fast_gray_config cfg = EPD_FAST_GRAY_CONFIG_DEFAULT;
  cfg.mono_black_pulses = cfg.mono_white_pulses = 1;
  cfg.pair_hold = false;
  cfg.no_trailing_hold = true;
  cfg.video_pulses = 16;
  cl_assert(!epd_fast_plan_init(&p, EPD_FAST_PLAN_GRAY_FULL, TW, TH, 0, &cfg, &mem));
  cfg.video_pulses = 7;
  cl_assert(epd_fast_plan_init(&p, EPD_FAST_PLAN_GRAY_FULL, TW, TH, 0, &cfg, &mem));

  // Exercise every packed shade combination, including both nibbles of the output byte.
  for (unsigned pattern = 0; pattern < 256; pattern++) {
    p.mode = EPD_FAST_PLAN_GRAY_FULL;
    memset(target, 0xff, sizeof(target));
    target[0] = pattern;
    target[1] = 255 - pattern;
    epd_fast_plan_seed_from_target(&p);
    prv_drive_until_idle(&p, nullptr, nullptr);
    epd_fast_plan_begin_motion(&p);
    uint8_t black[TW / 8], white[TW / 8];
    epd_fast_plan_emit_band(&p, 0, 1, false, black, white);
    for (int x = 0; x < 8; x++) {
      const unsigned byte = x < 4 ? pattern : 255 - pattern;
      const unsigned shade = (byte >> (2 * (x % 4))) & 3;
      const unsigned bit = 0x80U >> x;
      cl_assert_equal_i(!!(black[0] & bit), shade == 1);
      cl_assert_equal_i(!!(white[0] & bit), shade == 2);
      cl_assert_equal_i(!!(target[0] & bit), shade >= 2);
    }
    prv_drive_until_idle(&p, nullptr, nullptr);
    uint8_t row[TW / 8];
    memcpy(row, target, sizeof(row));
    row[0] ^= 0xff;
    cl_assert_equal_i(epd_fast_plan_submit_row_1bpp(&p, 0, row), 8);
    epd_fast_plan_emit_band(&p, 0, 1, false, black, white);
    cl_assert_equal_i(black[0], row[0] ^ 0xff);
    cl_assert_equal_i(white[0], row[0]);
    epd_fast_plan_commit(&p, true, false);
    cl_assert(!epd_fast_plan_busy(&p));
    cl_assert_equal_i(epd_fast_plan_submit_row_1bpp(&p, 0, row), 0);
    cl_assert(!epd_fast_plan_busy(&p));
  }
}

void test_epd_fast_plan__motion_settle_tracks_changes_even_after_reversal(void) {
  static uint8_t target[EPD_FAST_GRAY2BPP_BYTES(TW, TH)];
  static epd_fast_pixel_t pixels[TW * TH];
  static uint8_t active[EPD_FAST_MONO_BYTES(TW, TH)];
  struct epd_fast_plan p;
  const struct epd_fast_plan_buffers mem =
      {.target = target, .pixels = pixels, .active = active, .mono_counts = (uint8_t *)pixels};
  struct epd_fast_gray_config cfg = EPD_FAST_GRAY_CONFIG_DEFAULT;
  cfg.mono_black_pulses = cfg.mono_white_pulses = 1;
  cfg.pair_hold = false;
  cfg.no_trailing_hold = true;
  cl_assert(epd_fast_plan_init(&p, EPD_FAST_PLAN_GRAY_FULL, TW, TH, 0, &cfg, &mem));
  memset(target, 0xff, sizeof(target));
  epd_fast_plan_seed_from_target(&p);
  epd_fast_plan_begin_motion(&p);
  uint8_t columns[TW / 8];
  uint8_t dirty[EPD_FAST_MONO_BYTES(TW, TH)] = {0x01};
  uint8_t row[TW / 8] = {0x7f, 0xff, 0xff, 0xff};
  epd_fast_plan_submit_row_1bpp(&p, 0, row);
  epd_fast_plan_submit_row_1bpp(&p, 2, row);
  // Stale counter bits in a skipped row must not force a refresh.
  mem.mono_counts[TW / 8] = 0xff;
  cl_assert(epd_fast_plan_track_motion_band(&p, 0, 2, dirty, columns));
  cl_assert_equal_i(0, dirty[2 * TW / 8]);
  cl_assert_equal_i(0x80, columns[0]);
  cl_assert_equal_i(0, columns[3]);
  cl_assert(epd_fast_plan_track_motion_band(&p, 2, TH - 2, dirty, columns));
  epd_fast_plan_commit(&p, true, false);
  row[0] = 0xff;
  row[3] = 0xfd;
  epd_fast_plan_submit_row_1bpp(&p, 0, row);
  cl_assert(epd_fast_plan_track_motion_band(&p, 0, TH, dirty, columns));
  cl_assert_equal_i(2, columns[3]);
  cl_assert_equal_i(0x81, dirty[0]);
  cl_assert_equal_i(2, dirty[3]);
  cl_assert_equal_i(0, dirty[TW / 8]);
  cl_assert_equal_i(0x80, dirty[2 * TW / 8]);
  p.mono_multi_pulse = true;
  cl_assert(!epd_fast_plan_track_motion_band(&p, 0, TH, dirty, columns));
}

void test_epd_fast_plan__gray_full_pair_hold_and_history(void) {
  static uint8_t target[EPD_FAST_GRAY2BPP_BYTES(TW, TH)];
  static epd_fast_pixel_t pixels[TW * TH];
  static uint8_t active[EPD_FAST_MONO_BYTES(TW, TH)];
  static epd_fast_history_t history[TW * TH];
  struct epd_fast_plan p;
  const struct epd_fast_plan_buffers mem = {
    .target = target,
    .pixels = pixels,
    .active = active,
    .history = history,
  };
  cl_assert(epd_fast_plan_init(&p, EPD_FAST_PLAN_GRAY_FULL, TW, TH, 0U, nullptr, &mem));

  uint8_t bin[EPD_FAST_MONO_BYTES(TW, TH)];
  memset(bin, 0xFF, sizeof(bin)); /* Clean White */
  epd_fast_plan_seed_binary(&p, bin);
  cl_assert(!epd_fast_plan_busy(&p));

  /* Row 2: transition pixel 0 from W(3) -> L(2) (PAIR HOLD, 2 pulses) and pixel 1 from W(3) -> K(0)
   * (double-drive, 7 pulses). */
  uint8_t row[TW / 4];
  memset(row, 0xFF, sizeof(row));
  row[0] = (uint8_t)(2U | (0U << 2) | (3U << 4) | (3U << 6));
  cl_assert_equal_i(epd_fast_plan_submit_row_2bpp(&p, 2U, row), 2);
  cl_assert_equal_i(p.pending, 2);

  uint16_t y0 = 0, y1 = 0;
  cl_assert_equal_i(epd_fast_plan_scan_bounds(&p, false, &y0, &y1), 2);
  cl_assert_equal_i(y0, 2);
  cl_assert_equal_i(y1, 2);

  /* Follow-up mask must HOLD pixel 0 (W->L bit 14 = 1 in 0xC667) and double-drive pixel 1 (W->K bit
   * 12 = 0). */
  uint8_t blk[TW / 8], wht[TW / 8];
  epd_fast_plan_emit_band(&p, 2U, 1U, true, blk, wht);
  cl_assert_equal_i(blk[0] & 0x80U, 0U);
  cl_assert_equal_i(blk[0] & 0x40U, 0x40U);
  cl_assert_equal_i(wht[0], 0U);

  unsigned scans = 0, pairs = 0;
  prv_drive_until_idle(&p, &scans, &pairs);
  cl_assert_equal_i(pixels[2 * TW + 0].level, 128);
  cl_assert_equal_i(pixels[2 * TW + 1].level, 0);

  /* L(2) -> K(0) -> L(2) completed return must trigger history_returns (-1 dose). */
  row[0] = (uint8_t)(0U | (0U << 2) | (3U << 4) | (3U << 6));
  cl_assert_equal_i(epd_fast_plan_submit_row_2bpp(&p, 2U, row), 1);
  prv_drive_until_idle(&p, nullptr, nullptr);
  row[0] = (uint8_t)(2U | (0U << 2) | (3U << 4) | (3U << 6));
  cl_assert_equal_i(epd_fast_plan_submit_row_2bpp(&p, 2U, row), 1);
  cl_assert_equal_i(p.stats.history_returns, 1);
  /* Standard dose[0][2] = 4, reduced by -1 to 3. */
  cl_assert_equal_i(pixels[2 * TW + 0].remaining, 3);
  prv_drive_until_idle(&p, nullptr, nullptr);
  cl_assert_equal_i(pixels[2 * TW + 0].level, 128);
}

void test_epd_fast_plan__gray_pool_alloc_free_and_spill(void) {
  static uint8_t target[EPD_FAST_GRAY2BPP_BYTES(TW, TH)];
  static epd_fast_pixel_t pool[EPD_FAST_POOL_PIXELS(2U)];
  static uint8_t tile_map[EPD_FAST_POOL_TILES(TW, TH)];
  static uint8_t pool_free[2U];
  struct epd_fast_plan p;
  const struct epd_fast_plan_buffers mem = {
    .target = target,
    .pixels = pool,
    .tile_map = tile_map,
    .pool_free = pool_free,
  };
  cl_assert(epd_fast_plan_init(&p, EPD_FAST_PLAN_GRAY_POOL, TW, TH, 2U, nullptr, &mem));

  uint8_t bin[EPD_FAST_MONO_BYTES(TW, TH)];
  memset(bin, 0x00, sizeof(bin)); /* Clean Black */
  epd_fast_plan_seed_binary(&p, bin);
  cl_assert_equal_i(p.slots_free, 2);

  /* Touch 3 distinct 8x4 tiles on row 0: 2 take pool slots, 3rd spills cleanly. */
  uint8_t row[TW / 4];
  memset(row, 0x00, sizeof(row));
  row[0] = 0x03U; /* tile 0 -> W */
  row[2] = 0x02U; /* tile 1 -> L */
  row[4] = 0x03U; /* tile 2 -> W (spills!) */
  (void)epd_fast_plan_submit_row_2bpp(&p, 0U, row);
  cl_assert_equal_i(p.slots_free, 0);
  cl_assert_equal_i(p.stats.pool_spills, 1);

  prv_drive_until_idle(&p, nullptr, nullptr);
  /* All pool slots must be reclaimed once pixels land. */
  cl_assert_equal_i(p.slots_free, 2);
  cl_assert_equal_i(p.pending, 0);
}

void test_epd_fast_plan__pool_spill_all_gray_retires(void) {
  static uint8_t target[EPD_FAST_GRAY2BPP_BYTES(TW, TH)];
  static epd_fast_pixel_t pool[EPD_FAST_POOL_PIXELS(1U)];
  static uint8_t tile_map[EPD_FAST_POOL_TILES(TW, TH)];
  static uint8_t pool_free[1U];
  struct epd_fast_plan p;
  const struct epd_fast_plan_buffers mem = {
    .target = target,
    .pixels = pool,
    .tile_map = tile_map,
    .pool_free = pool_free,
  };
  cl_assert(epd_fast_plan_init(&p, EPD_FAST_PLAN_GRAY_POOL, TW, TH, 1U, nullptr, &mem));

  /* 1. Post-clean seed_from_target spill: verify L(2)->Black, D(1)->White, K/W->0V, follow=0/0. */
  uint8_t row[TW / 4];
  /* Tile 0 (bytes 0..1) takes the 1 pool slot; Tile 1 (bytes 2..3) spills to POOL_REFINE_TAG. */
  /* Tile 1 pixels 0..3: K(0), D(1), L(2), W(3) = 0b11_10_01_00 = 0xE4; pixels 4..7 = K(0) = 0x00.
   */
  memset(row, 0x00, sizeof(row));
  row[0] = 0x99U;
  row[2] = 0xE4U;
  for (uint16_t y = 0; y < TH; ++y) {
    epd_fast_plan_store_row_2bpp(&p, y, row);
  }
  epd_fast_plan_seed_from_target(&p);
  cl_assert(p.stats.pool_spills > 0U);
  uint8_t blk[TW / 8], wht[TW / 8];
  epd_fast_plan_emit_band(&p, 0U, 1U, false, blk, wht);
  cl_assert_equal_i(blk[1], 0x20U); /* bit 5 = pixel 2 = L(2) driven Black */
  cl_assert_equal_i(wht[1], 0x40U); /* bit 6 = pixel 1 = D(1) driven White */
  epd_fast_plan_emit_band(&p, 0U, 1U, true, blk, wht);
  cl_assert_equal_i(blk[1], 0x00U); /* PAIR HOLD: follow drives 0 */
  cl_assert_equal_i(wht[1], 0x00U);

  unsigned scans = 0U;
  prv_drive_until_idle(&p, &scans, nullptr);
  cl_assert(scans <= 12U);
  cl_assert_equal_i(p.pending, 0);
  cl_assert_equal_i(p.slots_free, 1);

  /* 2. Mid-animation submit_row_2bpp spill of all-gray tiles (POOL_SPILL_TAG) also retires. */
  memset(row, 0x99, sizeof(row)); /* alternating D(1) and L(2) only */
  for (uint16_t y = 0; y < TH; ++y) {
    (void)epd_fast_plan_submit_row_2bpp(&p, y, row);
  }
  cl_assert(epd_fast_plan_busy(&p));
  prv_drive_until_idle(&p, &scans, nullptr);
  cl_assert(scans <= 12U);
  cl_assert_equal_i(p.pending, 0);
  cl_assert_equal_i(p.slots_free, 1);
}

void test_epd_fast_plan__seed_from_target_refines_gray(void) {
  static uint8_t target[EPD_FAST_GRAY2BPP_BYTES(TW, TH)];
  static epd_fast_pixel_t pool[EPD_FAST_POOL_PIXELS(4U)];
  static uint8_t tile_map[EPD_FAST_POOL_TILES(TW, TH)];
  static uint8_t pool_free[4U];
  struct epd_fast_plan p;
  const struct epd_fast_plan_buffers mem = {
    .target = target,
    .pixels = pool,
    .tile_map = tile_map,
    .pool_free = pool_free,
  };
  cl_assert(epd_fast_plan_init(&p, EPD_FAST_PLAN_GRAY_POOL, TW, TH, 4U, nullptr, &mem));

  uint8_t argb[TW];
  memset(argb, 0xFF, sizeof(argb));
  for (uint16_t y = 0; y < TH; ++y) {
    epd_fast_plan_store_row_argb2222(&p, y, argb, false);
  }
  /* Place one DarkGray (0xD5 -> shade 1) and one LightGray (0xEA -> shade 2) pixel on row 4. */
  argb[0] = 0xD5U;
  argb[1] = 0xEAU;
  epd_fast_plan_store_row_argb2222(&p, 4U, argb, false);

  /* Binary export maps shade >= 2 -> White (1), shade < 2 -> Black (0). */
  uint8_t bin_row[TW / 8];
  epd_fast_plan_emit_binary_band(&p, 4U, 1U, bin_row);
  cl_assert_equal_i(bin_row[0], 0x7FU); /* bit 7 = 0 (D), bit 6..0 = 1 (L, W...) */

  /* seed_from_target queues exactly the 2 gray pixels for 4-shade refinement. */
  epd_fast_plan_seed_from_target(&p);
  cl_assert_equal_i(p.pending, 2);
  prv_drive_until_idle(&p, nullptr, nullptr);
  cl_assert_equal_i(p.slots_free, 4);
}

void test_epd_fast_plan__scroll_source_survives_reversals_and_skipped_rows(void) {
  alignas(4) uint8_t target[EPD_FAST_MONO_BYTES(TW, TH)];
  alignas(4) uint8_t counts[4U * EPD_FAST_MONO_BYTES(TW, TH)];
  const struct epd_fast_plan_buffers mem = {.target = target, .mono_counts = counts};
  struct epd_fast_plan p;
  cl_assert(epd_fast_plan_init(&p, EPD_FAST_PLAN_MONO_FULL, TW, TH, 0, nullptr, &mem));
  p.cfg.mono_black_pulses = p.cfg.mono_white_pulses = 1;
  p.cfg.no_trailing_hold = true;
  p.cfg.pair_hold = false;
  uint8_t source[sizeof(target)], black[sizeof(target)], white[sizeof(target)];
  for (unsigned i = 0; i < sizeof(source); i++) {
    source[i] = (uint8_t)(i * 37);
  }
  epd_fast_plan_seed_binary(&p, source);
  for (int frame = 0; frame < 32; frame++) {
    // Revisit a band after intervening frames with no changes to it.
    for (int y = frame % 3; y < TH; y += 3) {
      alignas(4) uint8_t row[TW / 8];
      memcpy(row, source + y * sizeof(row), sizeof(row));
      row[y % sizeof(row)] ^= 0x99;
      cl_assert_equal_i(epd_fast_plan_submit_row_1bpp(&p, y, row), 4);
    }
    epd_fast_plan_emit_band(&p, 0, TH, false, black, white);
    for (unsigned i = 0; i < sizeof(target); i++) {
      // The first scroll scan reconstructs its source from the target and drive masks.
      cl_assert_equal_i(target[i] ^ (black[i] | white[i]), source[i]);
      cl_assert_equal_i(black[i], source[i] & ~target[i]);
      cl_assert_equal_i(white[i], ~source[i] & target[i]);
    }
    epd_fast_plan_commit(&p, true, false);
    cl_assert(!epd_fast_plan_busy(&p));
    memcpy(source, target, sizeof(source));
  }
}

void test_epd_fast_plan__one_pulse_reuses_rows_and_changes_dose(void) {
  uint8_t target[EPD_FAST_MONO_BYTES(TW, TH)];
  uint8_t counts[4U * EPD_FAST_MONO_BYTES(TW, TH)];
  struct epd_fast_plan p;
  const struct epd_fast_plan_buffers mem = {.target = target, .mono_counts = counts};
  cl_assert(epd_fast_plan_init(&p, EPD_FAST_PLAN_MONO_FULL, TW, TH, 0U, nullptr, &mem));
  uint8_t bin[EPD_FAST_MONO_BYTES(TW, TH)];
  memset(bin, 0xff, sizeof(bin));
  epd_fast_plan_seed_binary(&p, bin);
  p.cfg.mono_black_pulses = p.cfg.mono_white_pulses = 1;
  uint8_t row[TW / 8], blk[TW / 8], wht[TW / 8];
  memset(row, 0xff, sizeof(row));
  row[0] = 0;
  cl_assert_equal_i(epd_fast_plan_submit_row_1bpp(&p, 1, row), 8);
  epd_fast_plan_commit(&p, true, false);
  cl_assert_equal_i(p.pending, 0);
  row[0] = 0x80;
  epd_fast_plan_submit_row_1bpp(&p, 1, row);
  row[1] = 0xfe;
  epd_fast_plan_submit_row_1bpp(&p, 1, row);
  cl_assert_equal_i(p.pending, 2);
  epd_fast_plan_emit_band(&p, 1, 1, false, blk, wht);
  cl_assert_equal_i(wht[0], 0x80);
  cl_assert_equal_i(blk[0], 0);
  cl_assert_equal_i(blk[1], 1);
  epd_fast_plan_commit(&p, true, false);
  p.cfg.mono_black_pulses = 2;
  row[2] = 0xfe;
  epd_fast_plan_submit_row_1bpp(&p, 1, row);
  epd_fast_plan_commit(&p, true, false);
  cl_assert_equal_i(p.pending, 1);
  epd_fast_plan_commit(&p, true, false);
  cl_assert_equal_i(p.pending, 0);
}

void test_epd_fast_plan__mono_full_bit_sliced_and_reversal(void) {
  static uint8_t target[EPD_FAST_MONO_BYTES(TW, TH)];
  static uint8_t counts[4U * EPD_FAST_MONO_BYTES(TW, TH)];
  struct epd_fast_plan p;
  const struct epd_fast_plan_buffers mem = {.target = target, .mono_counts = counts};
  cl_assert(epd_fast_plan_init(&p, EPD_FAST_PLAN_MONO_FULL, TW, TH, 0U, nullptr, &mem));

  uint8_t bin[EPD_FAST_MONO_BYTES(TW, TH)];
  memset(bin, 0xFF, sizeof(bin));
  epd_fast_plan_seed_binary(&p, bin);
  cl_assert(!p.mono_plane3_used);

  /* Flip byte 0 of row 1 to Black (8 pixels -> 7 pulses each, stays in 3-plane fast path). */
  uint8_t row[TW / 8];
  memset(row, 0xFF, sizeof(row));
  row[0] = 0x00U;
  cl_assert_equal_i(epd_fast_plan_submit_row_1bpp(&p, 1U, row), 8);
  cl_assert_equal_i(p.pending, 8);
  cl_assert(!p.mono_plane3_used);

  uint16_t y0 = 0, y1 = 0;
  cl_assert_equal_i(epd_fast_plan_scan_bounds(&p, false, &y0, &y1), 8);
  cl_assert_equal_i(y0, 1);
  cl_assert_equal_i(y1, 1);

  /* Run one PAIR HOLD scan (delivers 2 pulses -> 5 left), then reverse pixel 0 back to White. */
  epd_fast_plan_commit(&p, true, true);
  row[0] = 0x80U;
  cl_assert_equal_i(epd_fast_plan_submit_row_1bpp(&p, 1U, row), 1);
  cl_assert_equal_i(p.pending, 8);

  /* Mid-flight reversal reloads full 7-pulse budget so dithered motion never leaves trails. */
  uint8_t blk[TW / 8], wht[TW / 8];
  epd_fast_plan_emit_band(&p, 1U, 1U, false, blk, wht);
  cl_assert_equal_i(wht[0], 0x80U);
  cl_assert_equal_i(blk[0], 0x7FU);

  /* Drain 5 single pulses: the 7 black pixels settle (5 -> 0), reversed white pixel still has 2. */
  for (unsigned i = 0; i < 5U; ++i) {
    epd_fast_plan_commit(&p, true, false);
  }
  cl_assert_equal_i(p.pending, 1);
  epd_fast_plan_emit_band(&p, 1U, 1U, false, blk, wht);
  cl_assert_equal_i(wht[0], 0x80U);
  cl_assert_equal_i(blk[0], 0x00U);

  prv_drive_until_idle(&p, nullptr, nullptr);
  cl_assert_equal_i(p.pending, 0);

  /* Verify 4-plane mode engages for dose > 7 and auto-retires back to 3-plane once drained. */
  p.cfg.mono_black_pulses = 10U;
  p.cfg.mono_white_pulses = 10U;
  row[0] = 0x00U;
  cl_assert_equal_i(epd_fast_plan_submit_row_1bpp(&p, 2U, row), 8);
  cl_assert(p.mono_plane3_used);
  prv_drive_until_idle(&p, nullptr, nullptr);
  cl_assert_equal_i(p.pending, 0);
  cl_assert(!p.mono_plane3_used);
}

void test_epd_fast_plan__mono_tiled_per_pixel_and_bayer(void) {
  static uint8_t target[EPD_FAST_MONO_BYTES(TW, TH)];
  static uint8_t active[EPD_FAST_MONO_BYTES(TW, TH)];
  static uint8_t tile_rem[EPD_FAST_TILED_REM_BYTES(TW, TH)];
  struct epd_fast_gray_config cfg = EPD_FAST_GRAY_CONFIG_DEFAULT;
  cfg.pair_hold = false;
  cfg.mono_black_pulses = 8U;
  cfg.mono_white_pulses = 8U;

  struct epd_fast_plan p;
  const struct epd_fast_plan_buffers mem = {
    .target = target,
    .active = active,
    .tile_map = tile_rem,
  };
  cl_assert(epd_fast_plan_init(&p, EPD_FAST_PLAN_MONO_TILED, TW, TH, 0U, &cfg, &mem));

  uint8_t bin[EPD_FAST_MONO_BYTES(TW, TH)];
  memset(bin, 0xFF, sizeof(bin)); /* Clean White */
  epd_fast_plan_seed_binary(&p, bin);
  cl_assert(!epd_fast_plan_busy(&p));

  /* Flip only 1 pixel (bit 7 of byte 0, row 1) inside tile (0, 0). Unchanged 31 pixels in the
   * same 8x4 tile must stay 0/0 (0 V HOLD) on every scan. */
  uint8_t row[TW / 8];
  memset(row, 0xFF, sizeof(row));
  row[0] = 0x7FU;
  cl_assert_equal_i(epd_fast_plan_submit_row_1bpp(&p, 1U, row), 1);
  cl_assert_equal_i(p.pending, 1);

  uint16_t y0 = 0, y1 = 0;
  cl_assert_equal_i(epd_fast_plan_scan_bounds(&p, false, &y0, &y1), 1);
  cl_assert_equal_i(y0, 1);
  cl_assert_equal_i(y1, 1);

  uint8_t blk[TW / 8], wht[TW / 8];
  epd_fast_plan_emit_band(&p, 1U, 1U, false, blk, wht);
  cl_assert_equal_i(blk[0], 0x80U);
  cl_assert_equal_i(wht[0], 0x00U);
  epd_fast_plan_emit_band(&p, 0U, 1U, false, blk, wht);
  cl_assert_equal_i(blk[0], 0x00U);
  cl_assert_equal_i(wht[0], 0x00U);

  /* 8 drive scans + 1 trailing all-HOLD scan = 9 scans, then active mask clears cleanly. */
  unsigned scans = 0U;
  prv_drive_until_idle(&p, &scans, nullptr);
  cl_assert_equal_i(scans, 9);
  cl_assert_equal_i(p.pending, 0);
  cl_assert_equal_i(active[1U * (TW / 8) + 0U], 0x00U);

  /* 4x4 Bayer ordered dither: Black=0x00, White=0xFF, DarkGray/LightGray=non-constant dither. */
  uint8_t argb[TW];
  memset(argb, 0xC0U, sizeof(argb));
  epd_fast_plan_argb2222_row_to_1bpp(argb, TW, 0U, false, row);
  cl_assert_equal_i(row[0], 0x00U);

  memset(argb, 0xFFU, sizeof(argb));
  epd_fast_plan_argb2222_row_to_1bpp(argb, TW, 0U, false, row);
  cl_assert_equal_i(row[0], 0xFFU);

  memset(argb, 0xD5U, sizeof(argb)); /* DarkGray: luma=256 -> thresh 6 -> row 0 bayer {0,8,2,10} */
  epd_fast_plan_argb2222_row_to_1bpp(argb, TW, 0U, false, row);
  cl_assert_equal_i(row[0], 0xAAU); /* bits 7,5,3,1 set (bayer 0,2 < 6) */

  memset(argb, 0xEAU,
         sizeof(argb)); /* LightGray: luma=512 -> thresh 11 -> row 0 bayer {0,8,2,10} */
  epd_fast_plan_argb2222_row_to_1bpp(argb, TW, 0U, false, row);
  cl_assert_equal_i(row[0], 0xFFU); /* row 0 all < 11 */
  epd_fast_plan_argb2222_row_to_1bpp(argb, TW, 1U, false, row);
  cl_assert_equal_i(row[0], 0x55U); /* row 1 bayer {12,4,14,6}: bits 6,4,2,0 set */

  /* Rotated (flip_x = true) Bayer row: x=0 Black maps to rightmost bit of last byte. */
  memset(argb, 0xFFU, sizeof(argb));
  argb[0] = 0xC0U;
  epd_fast_plan_argb2222_row_to_1bpp(argb, TW, 0U, true, row);
  cl_assert_equal_i(row[0], 0xFFU);
  cl_assert_equal_i(row[(TW / 8U) - 1U], 0xFEU);

  memset(argb, 0xD5U, sizeof(argb));
  epd_fast_plan_argb2222_row_to_1bpp(argb, TW, 0U, true, row);
  cl_assert_equal_i(row[0], 0xAAU);

  /* Shared-byte odd-nibble isolation: tile 0 (low nibble) and tile 1 (high nibble) share
   * tile_rem[0]; staggered submission and retirement must not corrupt either nibble. */
  epd_fast_plan_seed_binary(&p, bin);
  memset(row, 0xFF, sizeof(row));
  row[0] = 0x7FU; /* tile 0 starts with rem=8 */
  cl_assert_equal_i(epd_fast_plan_submit_row_1bpp(&p, 0U, row), 1);
  cl_assert_equal_i(tile_rem[0], 0x08U);
  cl_assert_equal_i(p.pending, 1);

  /* Advance 3 scans so tile 0 reaches rem=5, then activate tile 1 (high nibble = 8). */
  for (unsigned s = 0; s < 3U; ++s) {
    epd_fast_plan_commit(&p, true, false);
  }
  cl_assert_equal_i(tile_rem[0], 0x05U);
  row[1] = 0xFEU; /* tile 1 bit 0 */
  cl_assert_equal_i(epd_fast_plan_submit_row_1bpp(&p, 0U, row), 1);
  cl_assert_equal_i(tile_rem[0], 0x85U);
  cl_assert_equal_i(p.pending, 2);

  /* Advance 5 scans: tile 0 retires (0) and clears active[0]; tile 1 remains at 3 with active[1].
   */
  for (unsigned s = 0; s < 5U; ++s) {
    epd_fast_plan_commit(&p, true, false);
  }
  cl_assert_equal_i(tile_rem[0], 0x30U);
  cl_assert_equal_i(p.pending, 1);
  cl_assert_equal_i(active[0], 0x00U);
  cl_assert_equal_i(active[1], 0x01U);
  epd_fast_plan_emit_band(&p, 0U, 1U, false, blk, wht);
  cl_assert_equal_i(blk[0], 0x00U);
  cl_assert_equal_i(blk[1], 0x01U);

  /* Remaining 3 drive scans + 1 trailing HOLD retire tile 1 cleanly. */
  prv_drive_until_idle(&p, &scans, nullptr);
  cl_assert_equal_i(scans, 4);
  cl_assert_equal_i(tile_rem[0], 0x00U);
  cl_assert_equal_i(active[1], 0x00U);
  cl_assert_equal_i(p.pending, 0);

  /* Verify PAIR HOLD double-drive also retires cleanly in MONO_TILED. */
  cfg.pair_hold = true;
  cl_assert(epd_fast_plan_init(&p, EPD_FAST_PLAN_MONO_TILED, TW, TH, 0U, &cfg, &mem));
  epd_fast_plan_seed_binary(&p, bin);
  memset(row, 0xFF, sizeof(row));
  row[0] = 0x7FU;
  cl_assert_equal_i(epd_fast_plan_submit_row_1bpp(&p, 1U, row), 1);
  unsigned pairs = 0U;
  prv_drive_until_idle(&p, &scans, &pairs);
  cl_assert_equal_i(pairs, 4); /* 8 pulses = 4 PAIR HOLD pairs */
  cl_assert_equal_i(scans, 5); /* 4 pairs + 1 trailing HOLD */
  cl_assert_equal_i(p.pending, 0);
  cl_assert_equal_i(active[1U * (TW / 8) + 0U], 0x00U);
}

void test_epd_fast_plan__odd_row_bytes_row_mask_and_no_trailing_hold(void) {
  enum {
    OW = 24U,
    OH = 16U,
    ORB = OW / 8U
  };
  static uint8_t target[EPD_FAST_MONO_BYTES(OW, OH)];
  static uint8_t counts[4U * EPD_FAST_MONO_BYTES(OW, OH)];
  struct epd_fast_gray_config cfg = EPD_FAST_GRAY_CONFIG_DEFAULT;
  cfg.pair_hold = false;
  cfg.no_trailing_hold = true;
  cfg.mono_black_pulses = 3U;
  cfg.mono_white_pulses = 6U;

  struct epd_fast_plan p;
  const struct epd_fast_plan_buffers mem = {.target = target, .mono_counts = counts};
  cl_assert(epd_fast_plan_init(&p, EPD_FAST_PLAN_MONO_FULL, OW, OH, 0U, &cfg, &mem));

  uint8_t bin[EPD_FAST_MONO_BYTES(OW, OH)];
  memset(bin, 0xFF, sizeof(bin));
  /* Seed row 13 black so flipping it to white uses mono_white_pulses = 6. */
  memset(bin + 13U * ORB, 0x00, ORB);
  epd_fast_plan_seed_binary(&p, bin);
  cl_assert(!epd_fast_plan_mono_band_active(&p, 0U, OH));

  /* Row 1: flip tail byte 2 to black (3 pulses). Row 13: flip tail byte 2 to white (6 pulses). */
  uint8_t row1[ORB] = {0xFFU, 0xFFU, 0xFEU};
  uint8_t row13[ORB] = {0x00U, 0x00U, 0x01U};
  cl_assert_equal_i(epd_fast_plan_submit_row_1bpp(&p, 1U, row1), 1);
  cl_assert_equal_i(epd_fast_plan_submit_row_1bpp(&p, 13U, row13), 1);
  cl_assert_equal_i(p.mono_y0, 1);
  cl_assert_equal_i(p.mono_y1, 13);
  cl_assert(epd_fast_plan_mono_band_active(&p, 0U, 4U));
  cl_assert(!epd_fast_plan_mono_band_active(&p, 4U, 8U));
  cl_assert(epd_fast_plan_mono_band_active(&p, 12U, 4U));
  cl_assert(!epd_fast_plan_mono_band_active(&p, 0U, 0U));

  uint16_t y0 = 0U, y1 = 0U;
  cl_assert_equal_i(epd_fast_plan_scan_bounds(&p, false, &y0, &y1), 2);
  cl_assert_equal_i(y0, 1);
  cl_assert_equal_i(y1, 13);

  uint8_t blk[ORB], wht[ORB];
  for (unsigned s = 0U; s < 3U; ++s) {
    epd_fast_plan_emit_band(&p, 1U, 1U, false, blk, wht);
    cl_assert_equal_i(blk[2], 0x01U);
    cl_assert_equal_i(wht[2], 0x00U);
    epd_fast_plan_emit_band(&p, 13U, 1U, false, blk, wht);
    cl_assert_equal_i(blk[2], 0x00U);
    cl_assert_equal_i(wht[2], 0x01U);
    epd_fast_plan_commit(&p, true, false);
    cl_assert(!p.hold_end_pending);
  }
  /* After 3 scans, row 1 retired and row 13 has 3 white pulses left: bounds & bitmask tighten. */
  cl_assert_equal_i(p.mono_y0, 13);
  cl_assert_equal_i(p.mono_y1, 13);
  cl_assert(!epd_fast_plan_mono_band_active(&p, 0U, 12U));
  cl_assert(epd_fast_plan_mono_band_active(&p, 12U, 4U));
  cl_assert_equal_i(epd_fast_plan_scan_bounds(&p, false, &y0, &y1), 1);
  cl_assert_equal_i(y0, 13);
  cl_assert_equal_i(y1, 13);

  /* Remaining 3 scans retire row 13 with no trailing HOLD scan (6 scans total). */
  for (unsigned s = 0U; s < 3U; ++s) {
    epd_fast_plan_commit(&p, true, false);
  }
  cl_assert(!epd_fast_plan_busy(&p));
  cl_assert(!p.hold_end_pending);
  cl_assert(!epd_fast_plan_mono_band_active(&p, 0U, OH));

  /* Also verify odd row_bytes (odd tile_row_base on ty=1) in MONO_TILED. */
  static uint8_t tiled_act[EPD_FAST_MONO_BYTES(OW, OH)];
  static uint8_t tiled_rem[EPD_FAST_TILED_REM_BYTES(OW, OH)];
  const struct epd_fast_plan_buffers tmem = {
    .target = target,
    .active = tiled_act,
    .tile_map = tiled_rem,
  };
  cl_assert(epd_fast_plan_init(&p, EPD_FAST_PLAN_MONO_TILED, OW, OH, 0U, &cfg, &tmem));
  epd_fast_plan_seed_binary(&p, bin);
  cl_assert_equal_i(epd_fast_plan_submit_row_1bpp(&p, 5U, row1), 1);
  epd_fast_plan_emit_band(&p, 5U, 1U, false, blk, wht);
  cl_assert_equal_i(blk[2], 0x01U);
  for (unsigned s = 0U; s < 3U; ++s) {
    epd_fast_plan_commit(&p, true, false);
  }
  cl_assert(!epd_fast_plan_busy(&p));
  cl_assert_equal_i(tiled_act[5U * ORB + 2U], 0x00U);
}

void test_epd_fast_plan__aligned_video_matches_unaligned_for_every_pulse_count(void) {
  enum {
    Width = 480,
    Height = 5,
    Bytes = EPD_FAST_MONO_BYTES(Width, Height)
  };
  alignas(4) uint8_t target[2][Bytes], counts[2][4 * Bytes + 4];
  alignas(4) uint8_t black[2][Bytes], white[2][Bytes], image[Bytes] = {};
  struct epd_fast_plan plan[2];
  for (unsigned i = 0; i < 2; ++i) {
    const struct epd_fast_plan_buffers mem = {.target = target[i], .mono_counts = counts[i] + i};
    cl_assert(
        epd_fast_plan_init(&plan[i], EPD_FAST_PLAN_MONO_FULL, Width, Height, 0, nullptr, &mem));
    plan[i].cfg.no_trailing_hold = true;
    plan[i].cfg.pair_hold = false;
    epd_fast_plan_seed_binary(&plan[i], image);
  }
  uint32_t seed = 0x8279;
  for (unsigned frame = 0; frame < 80; ++frame) {
    const unsigned y = (frame * 3) % Height;
    for (unsigned x = 0; x < Width / 8; ++x) {
      seed = seed * 1664525U + 1013904223U;
      image[x] ^= seed >> 24;
    }
    for (unsigned i = 0; i < 2; ++i) {
      struct epd_fast_plan *p = &plan[i];
      if (frame < 60) {
        p->cfg.mono_black_pulses = frame % 15 + 1;
        p->cfg.mono_white_pulses = 15 - frame % 15;
        epd_fast_plan_submit_row_1bpp(p, y, image);
      }
      epd_fast_plan_emit_band(p, 0, Height, false, black[i], white[i]);
      epd_fast_plan_commit(p, p->pending != 0, false);
    }
    cl_assert_equal_i(0, memcmp(black[0], black[1], Bytes));
    cl_assert_equal_i(0, memcmp(white[0], white[1], Bytes));
    cl_assert_equal_i(0, memcmp(counts[0], counts[1] + 1, 4 * Bytes));
    cl_assert_equal_i(plan[0].pending, plan[1].pending);
    cl_assert_equal_i(plan[0].mono_plane3_used, plan[1].mono_plane3_used);
  }
  cl_assert_equal_i(0, plan[0].pending);
}

void test_epd_fast_plan__uc8279_groups_only_single_pulse_motion(void) {
  epd_fast_pixel_t pixel = {};
  struct epd_fast_plan plan = {.mode = EPD_FAST_PLAN_MONO_FULL, .mem.pixels = &pixel};
  plan.cfg.mono_white_pulses = plan.cfg.mono_black_pulses = 1;
  cl_assert_equal_i(5, uc8279_fast_drive_for_plan(&plan, false, 1).frames);
  cl_assert(uc8279_fast_drive_for_plan(&plan, false, 1).track_masks);
  cl_assert(!uc8279_fast_drive_for_plan(&plan, true, 1).track_masks);
  plan.scrolling = true;
  struct uc8279_fast_drive drive = uc8279_fast_drive_for_plan(&plan, false, 1);
  cl_assert(drive.motion && drive.scroll_images && !drive.track_masks);
  cl_assert_equal_i(4, drive.frames);
  cl_assert(!uc8279_fast_drive_for_plan(&plan, true, 1).scroll_images);
  plan.cfg.mono_white_pulses = 10;
  cl_assert(!uc8279_fast_drive_for_plan(&plan, false, 1).scroll_images);
  plan.scrolling = false;
  plan.cfg.mono_black_pulses = 10;
  drive = uc8279_fast_drive_for_plan(&plan, false, 1);
  cl_assert(drive.motion && !drive.scroll_images && !drive.track_masks);
  cl_assert_equal_i(1, drive.frames);
  plan.mode = EPD_FAST_PLAN_GRAY_FULL;
  drive = uc8279_fast_drive_for_plan(&plan, false, 2);
  cl_assert(!drive.motion && !drive.scroll_images && drive.track_masks);
  cl_assert_equal_i(2, drive.frames);
}
