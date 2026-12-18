/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include "epd_fast_plan.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pbl/drivers/display.h>
#include <pbl/kernel/mutex.h>
#include <pbl/kernel/sem.h>
#include <pbl/kernel/thread.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EPD_FAST_FPS_RING_SIZE 32U

struct epd_fast_ops {
  /* Upload binary image from plan and start full clean refresh (fast, holds plan lock). */
  int (*full_clean_start)(void *ctx, const struct epd_fast_plan *plan);
  /* Wait for full clean BUSY to finish, sync planes, and power off rails (plan lock released). */
  int (*full_clean_wait)(void *ctx);
  /*
   * Optional single-shot balanced differential refresh (e.g. UC8279 OTP DU 0x5A, ~220 ms, no B/W
   * flash) for discrete UI / menus (!buf->continuous) and watchface entry/exit transitions.
   * When force_clear is true, drives every visible pixel (OLD = ~NEW) to scrub residual charge
   * from prior fast incremental scans without a full flashing clean.
   */
  int (*du_refresh_start)(void *ctx, const struct epd_fast_plan *plan, bool force_clear);
  int (*du_refresh_wait)(void *ctx);
  /* Enter fast mode: load LUT + voltages ONCE, disable ping-pong, power analog ON. */
  int (*enter_fast)(void *ctx, uint8_t frame_rate, uint8_t strength);
  /*
   * Optional lock-held mask preparation (CPU-only emit/transpose into backend TX buffers).
   * When provided and pair_hold is false, epd_fast commits and releases eng->lock before calling
   * upload_masks(ctx, nullptr, y0, y1, false) so SPI I/O never stalls KernelMain submits.
   */
  void (*prepare_masks)(void *ctx, const struct epd_fast_plan *plan, uint16_t y0, uint16_t y1,
                        bool follow, bool ram_reset);
  /* Upload explicit (black_mask, white_mask) planes for rows [y0 .. y1] inclusive. */
  int (*upload_masks)(void *ctx, const struct epd_fast_plan *plan, uint16_t y0, uint16_t y1,
                      bool follow);
  /* Trigger one fast scan covering [y0 .. y1] and wait until BUSY drops. */
  int (*scan_once)(void *ctx, uint16_t y0, uint16_t y1);
  /*
   * Optional async DRF pipelining (used when all three are non-null and pair_hold is false):
   *   scan_start: issue DRF and wait briefly for BUSY to assert, then return immediately.
   *   scan_busy:  non-blocking check returning true while the controller is scanning.
   *   scan_wait:  wait for the in-flight scan to finish and release the partial window.
   */
  int (*scan_start)(void *ctx, uint16_t y0, uint16_t y1);
  bool (*scan_busy)(void *ctx);
  /* Optional interruptible wait for BUSY release or a new frame on wake. */
  void (*scan_wait_event)(void *ctx, struct pbl_sem *wake);
  int (*scan_wait)(void *ctx);
  /* Toggle analog supply while keeping LUT and RAM warm in fast mode (optional). */
  int (*analog_power)(void *ctx, bool on);
  /* Leave fast mode cleanly (power off analog supply, optional deep sleep). */
  int (*leave_fast)(void *ctx);
  /*
   * Optional async frame-completion callback invoked from the EpdFast thread (never under lock)
   * once a submitted frame has been scanned onto the panel. When set, epd_fast_submit() returns
   * EPD_FAST_SUBMIT_ASYNC so slow high-res panels naturally pace compositor/modal redraws to
   * panel scan rate instead of letting 30 Hz animations saturate CPU.
   */
  void (*notify_complete)(void *ctx, int status);
  /*
   * Optional hooks called under io_lock around fast on/off shell toggles to synchronize with
   * a fallback stock display driver. Lock ordering: io_lock -> backend state lock -> eng->lock.
   * toggle_lock() returns with the backend lock held; toggle_unlock() releases it.
   */
  void (*toggle_lock)(void *ctx, bool enable);
  void (*toggle_unlock)(void *ctx);
};

enum epd_fast_submit_result {
  EPD_FAST_SUBMIT_DISABLED = 0,
  EPD_FAST_SUBMIT_DONE = 1,
  EPD_FAST_SUBMIT_ASYNC = 2,
};

struct epd_fast_config {
  const char *name;
  enum epd_fast_plan_mode mode;
  enum pbl_display_format format;
  uint16_t width;
  uint16_t height;
  uint8_t pool_slots;
  /* Row alignment for upload spans (1, 4, or 8; power of 2). */
  uint8_t align_rows;
  /* Controller frame-rate selector (e.g. 7 on SSD1681, 0x88 on SSD1677) and strength preset. */
  uint8_t frame_rate;
  uint8_t strength;
  /* Minimum period between scan-pair starts in ms (default 30 ms = 33.3 FPS cap). */
  uint16_t min_pair_period_ms;
  /* Idle time after last pixel lands before analog off / leave_fast (default 750 ms). */
  uint16_t idle_off_ms;
  /* Upload entire panel on PAIR HOLD follow-up scan (calibrates pulse width on 200x200). */
  bool full_hold_upload;
  /* Controller does not preserve untouched RAM rows across scans (forces full span). */
  bool ram_volatile;
  /* Fast scans after which a watchface->UI exit triggers a clean scrub (0 = never). */
  uint16_t clean_after_scans;
  /* Quiet idle auto-clean after N cumulative scans and idle_clean_ms of stillness (0 = off). */
  uint16_t idle_clean_scans;
  uint16_t idle_clean_ms;
  /* Periodic clean interval in seconds while continuously animating (0 = off). */
  uint32_t clean_interval_s;
  /* Optional gray/mono tuning overrides; NULL uses EPD_FAST_GRAY_CONFIG_DEFAULT. */
  const struct epd_fast_gray_config *gray_cfg;
  struct epd_fast_plan_buffers buffers;
  const struct epd_fast_ops *ops;
  void *ops_ctx;
  /* Caller-provided stack for the scan thread. */
  void *thread_stack;
  size_t thread_stack_size;
};

struct epd_fast_stats {
  uint32_t frames;
  uint32_t delivered_frames;
  uint32_t scans;
  uint32_t pair_scans;
  uint32_t du_scans;
  uint32_t cleans;
  uint32_t failures;
  uint32_t upload_ms;
  uint32_t prep_ms;
  uint32_t commit_ms;
  uint32_t spi_ms;
  uint32_t busy_ms;
  uint32_t total_ms;
  uint16_t last_u0;
  uint16_t last_u1;
  uint16_t fps_tenths;
  uint16_t peak_fps_tenths;
};

struct epd_fast {
  /* Lock ordering: always acquire io_lock before lock when both are needed. */
  struct pbl_mutex io_lock;
  struct pbl_mutex lock;
  struct pbl_sem wake;
  struct pbl_thread thread;
  struct epd_fast_plan plan;
  const struct epd_fast_ops *ops;
  void *ops_ctx;
  const char *name;
  enum pbl_display_format format;
  uint8_t align_rows;
  uint8_t frame_rate;
  uint8_t strength;
  uint16_t min_pair_period_ms;
  uint16_t idle_off_ms;
  uint16_t clean_after_scans;
  uint16_t idle_clean_scans;
  uint16_t idle_clean_ms;
  uint32_t clean_interval_s;
  bool full_hold_upload;
  bool ram_volatile;
  bool ready;
  bool enabled;
  bool in_flight;
  bool scan_inflight;
  uint64_t inflight_start_ms;
  bool in_fast;
  bool analog_on;
  bool ram_known;
  uint16_t ram_first;
  uint16_t ram_last;
  bool clean_pending;
  bool du_enabled;
  bool du_pending;
  bool du_force_clear;
  bool du_powered;
  bool fast_dirty;
  bool last_continuous;
  bool frame_dirty;
  bool complete_pending;
  uint32_t submit_seq;
  bool fps_overlay;
  bool fps_rotated;
  uint16_t last_drawn_fps_tenths;
  uint16_t shown_fps_tenths;
  uint64_t last_fps_hud_ms;
  uint32_t scans_since_clean;
  uint64_t last_clean_ms;
  uint64_t last_scan_start_ms;
  uint64_t last_yield_ms;
  uint32_t fps_ring_ms[EPD_FAST_FPS_RING_SIZE];
  uint8_t fps_ring_head;
  uint8_t fps_ring_count;
  struct epd_fast_stats stats;
};

int epd_fast_init(struct epd_fast *eng, const struct epd_fast_config *cfg);

static inline bool epd_fast_enabled(const struct epd_fast *eng) {
  return eng->ready && eng->enabled;
}

/*
 * Submit rows [y0 .. y1] of a PebbleOS display buffer to the fast engine.
 * Returns EPD_FAST_SUBMIT_DISABLED if fast mode is off/uninitialized, EPD_FAST_SUBMIT_DONE if
 * caller should invoke pbl_display_complete(disp, 0) immediately, or EPD_FAST_SUBMIT_ASYNC if
 * ops->notify_complete() will be invoked once the frame's scan finishes.
 */
enum epd_fast_submit_result epd_fast_submit(struct epd_fast *eng,
                                            const struct pbl_display_buffer *buf, uint16_t y0,
                                            uint16_t y1, bool rotated);

/* Wait until current scan/clean finishes, leave fast mode, and mark optical state unseeded. */
void epd_fast_invalidate(struct epd_fast *eng);

/* Wait until all in-flight pixels settle and any pending clean finishes. */
void epd_fast_drain(struct epd_fast *eng, uint32_t timeout_ms);

/* Request a full clean refresh when enabled and seeded. */
void epd_fast_request_clean(struct epd_fast *eng);

/* Acquire/release hardware + plan locks around fallback/clear SPI operations. */
void epd_fast_hw_lock(struct epd_fast *eng);
void epd_fast_hw_unlock(struct epd_fast *eng);

#ifdef __cplusplus
}
#endif
