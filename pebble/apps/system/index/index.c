/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

//! Index: ask by voice, see the answers. The mic records on the watch and streams to the phone
//! (CoreApp), which sends back the question and the answer. See DESIGN.md.

#ifdef CONFIG_APP_INDEX

#include "index.h"

#include "index_private.h"

#include <pbl/services/index_ring.h>

#include <string.h>

#include <pbl/kernel/assert.h>
#include <pbl/kernel/time.h>
#include <pbl/services/i18n/i18n.h>
#include <pbl/util/math.h>

#include <applib/app.h>
#include <applib/app_launch_reason.h>
#include <applib/app_malloc.h>
#include <applib/index_ring_service.h>
#include <applib/tick_timer_service.h>
#include <applib/touch_service.h>
#include <applib/ui/app_window_stack.h>
#include <process_state/app_state/app_state.h>
#include <resource/resource_ids.auto.h>

#define SELECT_GESTURE_CLICK_HOLD "short long"
#define RING_GESTURE_HOLD         "long"
#define SCROLL_REPEAT_MS          180
#define QUICK_LAUNCH_DELAY_MS     300
// A ring click this soon before a hold makes it the double click & hold.
#define RING_CLICK_GAP_MS 1500
// Touch, as the system's recognizers: a swipe right is Back.
#define SWIPE_MIN_PX 30
#define SWIPE_MS     300
#define TAP_SLOP_PX  8
#define DRAG_MIN_PX  3

IndexApp *index_app(void) {
  return app_state_get_user_data();
}

// Buttons
////////////////////////////////////////////////////////////////////////////////

static void prv_select(ClickRecognizerRef recognizer, void *context) {
  index_protocol_record(context, nullptr);
}

static void prv_select_double(ClickRecognizerRef recognizer, void *context) {
  index_protocol_record(context, SELECT_GESTURE_CLICK_HOLD);
}

static void prv_scroll(IndexApp *app, bool down) {
  if (index_feed_busy(app)) {
    return;
  }
  if (!index_feed_step(app, down)) {
    index_protocol_page(app, down);
  }
}

static void prv_up(ClickRecognizerRef recognizer, void *context) {
  prv_scroll(context, false);
}

static void prv_down(ClickRecognizerRef recognizer, void *context) {
  prv_scroll(context, true);
}

static void prv_click_config(void *context) {
  window_single_click_subscribe(BUTTON_ID_SELECT, prv_select);
  window_multi_click_subscribe(BUTTON_ID_SELECT, 2, 2, 0, true, prv_select_double);
  window_single_repeating_click_subscribe(BUTTON_ID_UP, SCROLL_REPEAT_MS, prv_up);
  window_single_repeating_click_subscribe(BUTTON_ID_DOWN, SCROLL_REPEAT_MS, prv_down);
}

// Touch
////////////////////////////////////////////////////////////////////////////////

#ifdef CONFIG_TOUCH
typedef struct {
  bool down;
  bool dragging;
  GPoint start;
  GPoint last;
  uint64_t start_ms;
  int16_t start_offset;
} TouchState;

static TouchState s_touch;

static void prv_touch(const TouchEvent *event, void *context) {
  IndexApp *app = context;
  TouchState *t = &s_touch;
  const GPoint point = GPoint(event->x, event->y);
  if (event->type == TouchEvent_Touchdown) {
    if (!index_feed_busy(app)) {
      index_feed_stop_scroll(app);
    }
    *t = (TouchState){
      .down = true,
      .start = point,
      .last = point,
      .start_ms = pbl_uptime_ms(),
      .start_offset = app->offset,
    };
    return;
  }
  if (!t->down) {
    return;
  }
  const int16_t dx = point.x - t->start.x;
  const int16_t dy = point.y - t->start.y;
  if (event->type == TouchEvent_PositionUpdate) {
    t->last = point;
    index_feed_track(app, point.y, pbl_uptime_ms());
    // Mostly sideways is a swipe, not a drag.
    if (!index_feed_busy(app) && (t->dragging || (ABS(dy) > DRAG_MIN_PX && ABS(dy) >= ABS(dx)))) {
      t->dragging = true;
      index_feed_scroll_by_drag(app, t->start_offset - dy);
    }
    return;
  }
  // Liftoff
  t->down = false;
  if (dx >= SWIPE_MIN_PX && 2 * ABS(dy) < dx && pbl_uptime_ms() - t->start_ms <= SWIPE_MS) {
    app_window_stack_pop_all(true);
    return;
  }
  if (t->dragging) {
    index_feed_fling(app, pbl_uptime_ms());
    return;
  }
  const bool tap = ABS(dx) <= TAP_SLOP_PX && ABS(dy) <= TAP_SLOP_PX;
  if (!tap) {
    return;
  }
  if (app->phase == IndexPhaseListening) {
    // While recording, the X drops it; a tap anywhere else ends it.
    if (index_feed_hit_cancel(app, t->start)) {
      index_protocol_cancel_recording(app);
    } else {
      index_protocol_record(app, nullptr);
    }
  } else if (!index_feed_busy(app) && index_feed_hit_dock(app, t->start)) {
    index_protocol_record(app, nullptr);
  }
}
#endif

// Ring
////////////////////////////////////////////////////////////////////////////////

static IndexRingState s_ring_state;

//! Hold to ask, release to end; a click just before the hold asks as the double click & hold.
static void prv_ring(IndexRingState state) {
  IndexApp *app = index_app();
  const IndexRingState previous = s_ring_state;
  s_ring_state = state;
  if (state != IndexRingStateUp) {
    app_timer_cancel(app->quick_timer);
    app->quick_timer = nullptr;
  }
  const uint64_t now = pbl_uptime_ms();
  if (state == IndexRingStateHeld) {
    // A hold asks; it never allows the call the last answer asked about.
    if (app->recording || app->confirm[0]) {
      return;
    }
    const bool click_hold = app->ring_click_ms && now - app->ring_click_ms < RING_CLICK_GAP_MS;
    app->ring_click_ms = 0;
    index_protocol_record(app, click_hold ? SELECT_GESTURE_CLICK_HOLD : RING_GESTURE_HOLD);
    app->ring_recording = app->recording;
  } else if (state == IndexRingStateUp) {
    if (previous == IndexRingStateDown) {
      app->ring_click_ms = now;
    } else if (previous == IndexRingStateHeld && app->recording && app->ring_recording) {
      index_protocol_end_recording(app);
    }
    app->ring_recording = false;
  }
}

// App
////////////////////////////////////////////////////////////////////////////////

static void prv_tick(struct pbl_tm *tick_time, TimeUnits units_changed) {
  index_feed_refresh_time(index_app());
}

static void prv_quick_launch(void *data) {
  IndexApp *app = data;
  app->quick_timer = nullptr;
  if (!app->recording && s_ring_state == IndexRingStateUp) {
    index_protocol_record(app, nullptr);
  }
}

static void prv_init(void) {
  IndexApp *app = app_zalloc_check(sizeof(*app));
  app_state_set_user_data(app);
  // All bulk state is one block in the volatile heap, freed on exit.
  app->store = app_malloc(sizeof(*app->store));
  PBL_ASSERTN(app->store);
  memset(app->store, 0, sizeof(*app->store));

  window_init(&app->window, WINDOW_NAME("Index"));
  window_set_click_config_provider_with_context(&app->window, prv_click_config, app);
  index_feed_init(app);
  index_protocol_init(app);
  app_window_stack_push(&app->window, true);
  tick_timer_service_subscribe(MINUTE_UNIT, prv_tick);

#ifdef CONFIG_TOUCH
  app_touch_navigation_enable(false);
  touch_service_subscribe(prv_touch, app);
#endif

  s_ring_state = index_ring_service_peek();
  index_ring_service_subscribe(prv_ring);
#ifdef CONFIG_SERVICE_INDEX_RING
  pbl_bt_index01_boost(true);
#endif
  if (s_ring_state == IndexRingStateHeld) {
    // Opened by a ring press, already a hold: the pre-roll is running.
    s_ring_state = IndexRingStateDown;
    prv_ring(IndexRingStateHeld);
  } else if (s_ring_state == IndexRingStateUp && app_launch_reason() == APP_LAUNCH_QUICK_LAUNCH) {
    app->quick_timer = app_timer_register(QUICK_LAUNCH_DELAY_MS, prv_quick_launch, app);
  }
}

static void prv_deinit(void) {
  IndexApp *app = index_app();
  index_ring_service_unsubscribe();
#ifdef CONFIG_SERVICE_INDEX_RING
  pbl_bt_index01_boost(false);
#endif
#ifdef CONFIG_TOUCH
  touch_service_unsubscribe();
#endif
  tick_timer_service_unsubscribe();
  app_timer_cancel(app->quick_timer);
  index_protocol_deinit(app);
  index_feed_deinit(app);
  app_free(app->store);
  app->store = nullptr;
}

static void prv_main(void) {
  prv_init();
  app_event_loop();
  prv_deinit();
}

const PebbleProcessMd *index_app_get_info(void) {
  static const PebbleProcessMdSystem s_index_app_info = {
    .common =
        {
          .main_func = prv_main,
          // The Alloy watchapp's: CoreApp and the ring service talk to this one.
          .uuid = {0xf7, 0x7f, 0xce, 0x2d, 0x60, 0x16, 0x47, 0xd5, 0x84, 0xdb, 0x98, 0x43, 0x35,
                   0x03, 0x96, 0x81},
        },
    .name = i18n_noop("Index"),
    .icon_resource_id = RESOURCE_ID_MIC_BANNER_ICON,
  };
  return (const PebbleProcessMd *)&s_index_app_info;
}

#endif
