/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include "index_codec.h"
#include "index_json.h"
#include "index_layout.h"
#include "index_motion.h"

#include <stdbool.h>
#include <stdint.h>

#include <applib/app_malloc.h>
#include <applib/app_timer.h>
#include <applib/fonts/fonts.h>
#include <applib/graphics/gdraw_command_image.h>
#include <applib/ui/animation.h>
#include <applib/ui/layer.h>
#include <applib/ui/window.h>
#include <kernel/volatile_heap.h>

// Page entries kept: a turn adds two, the oldest go first.
#define INDEX_CAPACITY 9
// Feed turns the phone sends a page of.
#define INDEX_FEED_TURNS   4
#define INDEX_CONFIRM_SIZE 64
#define INDEX_NOTICE_SIZE  64
#define INDEX_WAVE_BARS    31

// 8 kHz 4-bit ADPCM is 4 KB/s. The spool holds the longest recording plus the ring's pre-roll.
#ifdef CONFIG_KERNEL_VOLATILE_HEAP
#define INDEX_MAX_RECORDING_MS (5 * 60 * 1000)
#else
#define INDEX_MAX_RECORDING_MS (10 * 1000)
#endif
#define INDEX_SPOOL_SIZE ((INDEX_MAX_RECORDING_MS / 1000 + 2) * 4096)
#define INDEX_CHUNK      2000

// Bulk state goes in PSRAM. Without it (the emulator) the kernel heap is too small for the
// spool: the app heap holds it all instead.
#ifdef CONFIG_KERNEL_VOLATILE_HEAP
#define index_bulk_alloc kernel_volatile_malloc
#define index_bulk_free  kernel_volatile_free
#else
#define index_bulk_alloc app_malloc
#define index_bulk_free  app_free
#endif

typedef enum {
  IndexPhaseIdle,
  IndexPhaseListening, //!< The dock's pill: recording, or waiting for the question
  IndexPhaseLifting,   //!< The pill becomes the question's bubble
  IndexPhaseThinking,  //!< The cube turns until the answer is in
  IndexPhaseAnswering, //!< A card's icon unfolds and flies; the answer lands
  IndexPhaseRegrowing, //!< The mic unfolds back into its bubble
} IndexPhase;

typedef enum {
  IndexScrollEase,  //!< a ScrollLayer's animated offset
  IndexScrollMoook, //!< Up / Down: card icons stretch along
  IndexScrollFling, //!< a drag let go fast
} IndexScrollKind;

//! Bulk state, in the volatile heap (PSRAM) while the app is open.
typedef struct {
  // A turn adds two entries to a page trimmed below INDEX_CAPACITY.
  IndexItem items[INDEX_CAPACITY + 1];
  int count;
  //! The answer waiting for the cube to close
  IndexItem answer;
  bool answer_ready;
  //! A feed page coming in a turn at a time: a question and its answer each
  IndexItem staged[2 * INDEX_FEED_TURNS];
  int staged_count;     //!< turns the phone said the page has (at most INDEX_FEED_TURNS kept)
  uint32_t staged_mask; //!< turns received
  bool staged_pending;  //!< complete, waiting for the turn to end
  bool staged_latest;   //!< rest on the latest, not at the end
  char base64[INDEX_CHUNK * 4 / 3 + 4];
} IndexStore;

typedef struct {
  Window window;
  Layer layer;
  IndexStore *store;

  // Fonts and metrics
  GFont font;
  GFont clock_font;
  IndexMetrics metrics;
  int16_t content_height;

  // Art: one of each, kept while open
  GDrawCommandImage *tail;
  GDrawCommandImage *query_tail;
  GColor tail_color;
  GColor query_tail_color;
  GDrawCommandImage *mic;
  GDrawCommandImage *icons[3]; //!< by IndexWidget, 36 px
  GDrawCommandImage *docks[3]; //!< by IndexWidget, as they unfold in the dock
  GDrawCommandImage *scratch;  //!< a scaled copy of one of the above
  size_t scratch_size;

  // Scrolling
  int16_t offset;
  Animation *scroll;
  int16_t scroll_from;
  int16_t scroll_to;
  IndexScrollKind scroll_kind;
  bool stepping;         //!< an Up / Down step runs: card icons stretch
  int32_t step_progress; //!< its linear progress
  AppTimer *bar_timer;
  bool bar_visible;
  IndexTouchSample trail[INDEX_FLING_SAMPLES];
  int trail_count;

  // The turn. Every animation runs off one frame timer, stopped when none is left.
  IndexPhase phase;
  uint64_t phase_start_ms;
  AppTimer *frame_timer;
  // Listening
  bool listen_recording; //!< the mic records: the X shows once the pill is open
  bool cancellable;      //!< the X shows
  bool open_done;
  int16_t pill_inset; //!< the pill leaves room for the X, from the start of a recording
  int8_t wave_half;   //!< bars revealed either side of the middle, -1 none
  uint8_t levels[INDEX_WAVE_BARS];
  // Lift
  IndexLift lift;
  IndexLiftFrame lift_frame;
  int16_t lift_scroll_from;
  int16_t lift_scroll_to;
  int lift_item;
  // The question's words fading in
  uint64_t fade_start_ms;
  int fade_item; //!< -1: none
  // Thinking cube
  uint8_t cube_stage;
  uint64_t cube_stage_ms;
  uint64_t think_start_ms;
  bool cube_stop;
  GBitmap *cube_frame;
  int cube_frame_index;
  // The answer rising into place
  uint64_t reveal_start_ms;
  int reveal_item; //!< -1: none
  // The icon transition: a card's icon unfolding and flying, or the mic unfolding back
  IndexUnfold unfold;
  GDrawCommandImage *unfold_image; //!< one of the art above; nullptr: none running
  uint64_t unfold_start_ms;
  bool unfold_only;
  bool unfold_flying;
  int landing_item; //!< -1: none; its icon is the one flying

  uint32_t history_crc; //!< of the turns last saved

  char notice[INDEX_NOTICE_SIZE];
  AppTimer *notice_timer;
  char clock[12];

  // Phone
  bool ready; //!< the phone answered the handshake: we may write
  bool outbox_busy;
  int32_t request; //!< 0: none
  int32_t next_request;
  char confirm[INDEX_CONFIRM_SIZE];
  int32_t confirm_rid;
  int16_t feed_offset;
  int16_t page_wanted; //!< -1: none
  AppTimer *page_timer;
  AppTimer *ready_timer;
  AppTimer *reply_timer;
  bool reply_is_spool;

  // Recording and its spool (volatile heap, while a request holds it)
  uint8_t *spool;
  int32_t spool_len;
  int32_t spool_sent;
  uint64_t end_sent_ms; //!< 0: the end goes once the last chunk has
  bool recording;
  const char *gesture;
  AppTimer *record_timer;
  AppTimer *poll_timer;
  AppTimer *end_timer;
  IndexAdpcm adpcm;
  uint32_t loudest; //!< mean square of the loudest frame since the last poll
  int32_t peak_db10;

  // Ring
  bool ring_recording; //!< the recording is the ring's: its release sends it
  uint64_t ring_click_ms;
  AppTimer *quick_timer;
} IndexApp;

IndexApp *index_app(void);

// index_protocol.c
void index_protocol_init(IndexApp *app);
void index_protocol_deinit(IndexApp *app);
//! Select, a tap on the dock, or the ring. `gesture`: the ring button sequence it is routed as.
void index_protocol_record(IndexApp *app, const char *gesture);
void index_protocol_end_recording(IndexApp *app);
void index_protocol_cancel_recording(IndexApp *app);
void index_protocol_page(IndexApp *app, bool down);
void index_protocol_pump(IndexApp *app);
//! A turn ended: a deferred feed page lands now.
void index_protocol_turn_idle(IndexApp *app);

// index_audio.c
//! @return a MicCaptureStartResult
int index_audio_start(IndexApp *app);
void index_audio_stop(IndexApp *app);
void index_audio_free(IndexApp *app);
//! The waveform's level since the last call, 0..255.
uint8_t index_audio_level(IndexApp *app);

// index_feed_layer.c
void index_feed_init(IndexApp *app);
void index_feed_deinit(IndexApp *app);
//! Sizes an item for the page from its text (type and widget set).
void index_feed_size_item(IndexApp *app, IndexItem *item);
void index_feed_set_text(IndexItem *item, const char *text);
void index_feed_relayout(IndexApp *app);
void index_feed_scroll_to(IndexApp *app, int16_t offset, bool animated);
//! Up / Down to the next stop; false at the end of the page.
bool index_feed_step(IndexApp *app, bool down);
void index_feed_scroll_by_drag(IndexApp *app, int16_t offset);
void index_feed_show_notice(IndexApp *app, const char *text);
void index_feed_refresh_time(IndexApp *app);
//! Opens the dock's pill; `recording` shows the X.
void index_feed_listen(IndexApp *app, bool recording);
void index_feed_push_level(IndexApp *app, uint8_t level);
void index_feed_recording_stopped(IndexApp *app);
//! The pill closes back into the mic, with an optional notice.
void index_feed_cancel_listening(IndexApp *app, const char *notice);
//! The question came: it goes on the page and the cube turns.
void index_feed_heard(IndexApp *app, const char *question);
//! The answer is in `store->answer`: it lands once the cube closes.
void index_feed_answered(IndexApp *app);
//! A failure: a notice while listening, else a "Sorry" reply.
void index_feed_failed(IndexApp *app, const char *message);
//! Replaces the page with the staged feed.
void index_feed_set_turns(IndexApp *app, bool latest);
bool index_feed_busy(IndexApp *app);
//! A drag let go: the page coasts on.
void index_feed_fling(IndexApp *app, uint32_t release_ms);
//! The finger's position for a fling.
void index_feed_track(IndexApp *app, int16_t y, uint32_t ms);
void index_feed_stop_scroll(IndexApp *app);
//! Hit tests, in screen coordinates.
bool index_feed_hit_dock(IndexApp *app, GPoint point);
bool index_feed_hit_cancel(IndexApp *app, GPoint point);

// index_dock.c
void index_dock_init(IndexApp *app);
void index_dock_deinit(IndexApp *app);
//! The pill `open` (0..1024+) of the way from the mic's bubble to the divider: left, width, radius.
void index_dock_pill(int32_t open, int16_t inset, int16_t out[3]);
//! The dock: the divider and on it the pill, the cube, or the mic in its bubble.
void index_dock_draw(IndexApp *app, GContext *ctx);
//! What rises over the page: the lift's bubble and the flying icon.
void index_dock_draw_over(IndexApp *app, GContext *ctx);
//! A PDC scaled into `box`; `unfold_ms` >= 0 sets its strokes as the icon transition's at then.
void index_dock_draw_pdc(IndexApp *app, GContext *ctx, GDrawCommandImage *image, GRect box,
                         int32_t unfold_ms);
