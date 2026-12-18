/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "touch_service.h"

#include "touch_service_private.h"

#include <pbl/kernel/fatal.h>

#include <applib/event_service_client.h>
#if defined(CONFIG_PLATFORM_TDECKPRO) || defined(CONFIG_READER_GREY)
#include <applib/graphics/framebuffer.h>
#ifdef CONFIG_READER_GREY
#include <applib/graphics/reader_viewport.h>
#endif
#endif
#include <kernel/events.h>
#include <kernel/kernel_applib_state.h>
#include <kernel/pebble_tasks.h>
#include <process_state/app_state/app_state.h>
#include <syscall/syscall.h>

//! @return the per-task touch service state, or NULL if the current task is
//! not permitted to use the touch service (e.g. background workers, or
//! watchfaces). Callers must no-op when this returns NULL.
static TouchServiceState *prv_get_state(void) {
  PebbleTask task = pebble_task_get_current();
  switch (task) {
    case PebbleTask_App:
      // Touch is reserved for watchapps; watchfaces must not consume it.
      if (sys_app_is_watchface()) {
        return nullptr;
      }
      return app_state_get_touch_service_state();
    case PebbleTask_KernelMain:
      return kernel_applib_get_touch_service_state();
    case PebbleTask_Worker:
      // Touch is not available to background workers — they have no UI.
      return nullptr;
    default:
      pbl_panic();
  }
}

static void prv_handle_touch_event(PebbleEvent *e, void *context) {
  TouchServiceState *state = prv_get_state();
  if (!state || e->type != PEBBLE_TOUCH_EVENT) {
    return;
  }
  TouchEvent touch = e->touch.event;
#ifdef CONFIG_READER_GREY
  if (pebble_task_get_current() == PebbleTask_App) {
    const GSize size = app_state_get_framebuffer()->size;
    const int scale = reader_app_scale(size);
    if (scale > 1) {
      const GRect viewport = reader_app_viewport(size);
      if (touch.type == TouchEvent_Touchdown) {
        // A missing liftoff must not leave a legacy app repeating forever.
        if (state->margin_contact && state->reader_controls &&
            state->margin_button != NUM_BUTTONS) {
          const TouchEvent cancel = {.type = TouchEvent_Liftoff, .non_navigational = true};
          state->reader_controls(&cancel, state);
        }
        const GPoint point = GPoint(touch.x, touch.y);
        state->margin_contact = !grect_contains_point(&viewport, &point);
      }
      if (state->margin_contact) {
        if (state->reader_controls) {
          state->reader_controls(&touch, state);
        }
        return;
      }
      // Both widget recognizers and the raw slot need coordinates in the app grid.
      touch.x = reader_app_coordinate(touch.x, viewport.origin.x, scale);
      touch.y = reader_app_coordinate(touch.y, viewport.origin.y, scale);
    }
  }
#endif
  // The system slot sees each event first, then the app-facing raw slot.
  if (state->system_handler) {
    state->system_handler(&touch, state->system_context);
  }
  if (state->raw_handler) {
#if defined(CONFIG_PLATFORM_TDECKPRO) || defined(CONFIG_READER_GREY)
    if (pebble_task_get_current() == PebbleTask_App) {
      TouchEvent app_touch = touch;
      const GSize size = app_state_get_framebuffer()->size;
#ifdef CONFIG_PLATFORM_TDECKPRO
      app_touch.x -= e->touch.app_origin_x;
      app_touch.y -= e->touch.app_origin_y;
#endif
      if (app_touch.type == TouchEvent_Touchdown) {
        state->raw_started_in_viewport =
            app_touch.x >= 0 && app_touch.x < size.w && app_touch.y >= 0 && app_touch.y < size.h;
      }
      if (state->raw_started_in_viewport) {
        state->raw_handler(&app_touch, state->raw_context);
      }
      if (app_touch.type == TouchEvent_Liftoff) {
        state->raw_started_in_viewport = false;
      }
      return;
    }
#endif
    state->raw_handler(&touch, state->raw_context);
  }
}

//! Bring the shared event-service subscription in line with the slots: keep it
//! while either slot is occupied, drop it once both are empty.
static void prv_update_subscription(TouchServiceState *state) {
  bool want = (state->system_handler != nullptr) || (state->raw_handler != nullptr);
#ifdef CONFIG_READER_GREY
  want |= state->reader_controls != nullptr;
#endif
  if (want && !state->subscribed) {
    state->event_info = (EventServiceInfo){
      .type = PEBBLE_TOUCH_EVENT,
      .handler = prv_handle_touch_event,
    };
    event_service_client_subscribe(&state->event_info);
    state->subscribed = true;
  } else if (!want && state->subscribed) {
    event_service_client_unsubscribe(&state->event_info);
    state->subscribed = false;
  }
}

#ifdef CONFIG_READER_GREY
void touch_service_set_reader_controls(TouchServiceHandler handler) {
  TouchServiceState *state = prv_get_state();
  if (state) {
    state->reader_controls = handler;
    state->margin_button = NUM_BUTTONS;
    state->margin_pressed = false;
    state->margin_contact = false;
    prv_update_subscription(state);
  }
}
#endif

void touch_service_set_system_handler(TouchServiceHandler handler, void *context) {
  TouchServiceState *state = prv_get_state();
  if (!state) {
    return;
  }
  state->system_handler = handler;
  state->system_context = context;
  prv_update_subscription(state);
}

void touch_service_subscribe(TouchServiceHandler handler, void *context) {
  TouchServiceState *state = prv_get_state();
  if (!state) {
    return;
  }
  state->raw_handler = handler;
  state->raw_context = context;
#if defined(CONFIG_PLATFORM_TDECKPRO) || defined(CONFIG_READER_GREY)
  state->raw_started_in_viewport = false;
#endif
  sys_touch_reset();
  sys_touch_set_raw_subscribed(handler != nullptr);
  prv_update_subscription(state);
}

void touch_service_unsubscribe(void) {
  TouchServiceState *state = prv_get_state();
  if (!state) {
    return;
  }
  // Clear only the app-facing raw slot; the system slot persists.
  state->raw_handler = nullptr;
  state->raw_context = nullptr;
  sys_touch_set_raw_subscribed(false);
  prv_update_subscription(state);
}

bool touch_service_is_enabled(void) {
  return sys_touch_service_is_enabled();
}

void app_touch_navigation_enable(bool enable) {
  if (pebble_task_get_current() != PebbleTask_App) {
    return;
  }
  app_touch_nav_set_participating(enable);
}

void touch_service_state_init(TouchServiceState *state) {
  *state = (TouchServiceState){};
}
