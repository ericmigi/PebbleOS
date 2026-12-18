/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "app_fetch_ui.h"

#include <inttypes.h>
#include <string.h>

#include <pbl/i18n/i18n.h>
#include <pbl/kernel/malloc.h>
#include <pbl/logging/logging.h>
#include <pbl/services/app_fetch_endpoint.h>
#include <pbl/services/battery/battery_charger.h>
#include <pbl/services/compositor/compositor_transitions.h>

#include <applib/app.h>
#include <applib/app_malloc.h>
#include <applib/fonts/fonts.h>
#include <applib/touch_service.h>
#include <applib/ui/app_window_stack.h>
#include <applib/ui/menu_cell_layer.h>
#include <applib/ui/progress_window.h>
#include <applib/ui/ui.h>
#include <process_management/app_install_manager.h>
#include <process_management/worker_manager.h>
#include <process_state/app_state/app_state.h>
#include <shell/normal/watchface.h>
#include <shell/system_theme.h>

#define FAIL_PAUSE_MS         1000
#define SCROLL_OUT_MS         250
#define BAR_HEIGHT            6
#define BAR_WIDTH             80
#define BAR_TO_TRANS_MS       160
#define TRANS_TO_DOT_MS       90
#define DOT_TRANSITION_RADIUS 13
#define DOT_COMPOSITOR_RADIUS 7
#define DOT_OFFSET            25
#define UPDATE_INTERVAL       200
#define UPDATE_AMOUNT         2
#define FAILURE_PERCENT       15
#define INITIAL_PERCENT       0

//! App data
typedef struct {
  //! UI
  ProgressWindow window;

  //! App fetch result
  AppFetchResult result;

  //! Data
  AppInstallEntry install_entry;
  AppFetchUIArgs next_app_args;
  EventServiceInfo fetch_event_info;
  EventServiceInfo connect_event_info;

  bool done;
} AppFetchUIData;

static void prv_set_progress(AppFetchUIData *data, int16_t progress) {
  progress_window_set_progress(&data->window, progress);
}

// Launch the desired app
static void prv_app_fetch_launch_app(AppFetchUIData *data) {
  // Let's launch the application we just fetched.
  PBL_LOG_DBG("App Fetch: Putting launch event");

  // if this was launched by the phone, it's probably a new install
  if ((data->next_app_args.common.reason == APP_LAUNCH_PHONE) && !battery_is_usb_connected()) {
    vibes_short_pulse();
  }

  // Allocate and initialize the data that would have been sent to the app originally before the
  // fetch request.
  PebbleLaunchAppEventExtended *ext = pbl_malloc_check(sizeof(PebbleLaunchAppEventExtended));
  *ext = (PebbleLaunchAppEventExtended){
    .common = data->next_app_args.common,
    .wakeup = data->next_app_args.wakeup_info
  };
  ext->common.transition = compositor_dot_transition_app_fetch_get();
  if ((data->next_app_args.common.reason == APP_LAUNCH_WAKEUP) &&
      (data->next_app_args.common.args != nullptr)) {
    ext->common.args = &data->next_app_args.wakeup_info;
  }

  PebbleEvent launch_event = {
    .type = PEBBLE_APP_LAUNCH_EVENT,
    .launch_app = {.id = data->next_app_args.app_id, .data = ext}
  };

  event_put(&launch_event);
}

///////////////////////////////
// Animation Related Functions
///////////////////////////////

static void prv_remote_comm_session_event_handler(PebbleEvent *event, void *context) {
  AppFetchUIData *data = app_state_get_user_data();
  if (event->bluetooth.comm_session_event.is_open &&
      event->bluetooth.comm_session_event.is_system) {
    progress_window_pop(&data->window);
  }
}

static void prv_set_progress_failure(AppFetchUIData *data) {
  uint32_t icon;
  const char *message;
  switch (data->result) {
    case AppFetchResultNoBluetooth:
      icon = TIMELINE_RESOURCE_WATCH_DISCONNECTED;
      message = pbl_i18n_get("Not connected", data);
      // Subscribe to the BT remote app connect event
      data->connect_event_info = (EventServiceInfo){
        .type = PEBBLE_COMM_SESSION_EVENT,
        .handler = prv_remote_comm_session_event_handler
      };
      event_service_client_subscribe(&data->connect_event_info);
      break;
    case AppFetchResultNoData:
      icon = TIMELINE_RESOURCE_CHECK_INTERNET_CONNECTION;
#if PBL_ROUND
      // TODO: peek layer should do its own line wrapping
      message = pbl_i18n_get("No internet\nconnection", data);
#else
      message = pbl_i18n_get("No internet connection", data);
#endif
      break;
    case AppFetchResultIncompatibleJSFailure:
      icon = TIMELINE_RESOURCE_GENERIC_WARNING;
      message = pbl_i18n_get("Incompatible JS", data);
      break;
    case AppFetchResultGeneralFailure:
    case AppFetchResultUUIDInvalid:
    case AppFetchResultPutBytesFailure:
    case AppFetchResultTimeoutError:
    case AppFetchResultPhoneBusy:
    default:
      icon = TIMELINE_RESOURCE_GENERIC_WARNING;
      message = pbl_i18n_get("Failed", data);
      break;
  }

#ifdef CONFIG_READER_GREY
  if (data->result == AppFetchResultNoBluetooth) {
    layer_set_hidden(&data->window.progress_layer.layer, true);
    layer_mark_dirty(window_get_root_layer(&data->window.window));
    return;
  }
#endif
  progress_window_set_result_failure(&data->window, icon, message,
                                     PROGRESS_WINDOW_DEFAULT_FAILURE_DELAY_MS);

  if (!battery_is_usb_connected()) {
    vibes_short_pulse();
  }
}

static void prv_progress_window_finished(ProgressWindow *window, bool success, void *context) {
  AppFetchUIData *data = context;
  if (!success) {
    return;
  }

  AppInstallEntry entry;
  if (!app_install_get_entry_for_install_id(data->next_app_args.app_id, &entry)) {
    PBL_LOG_WRN("App Fetch: entry %" PRId32 " gone after fetch, not launching",
                data->next_app_args.app_id);
    app_window_stack_pop(true);
    return;
  }

  prv_app_fetch_launch_app(data);
}

////////////////////////////
// Internal Helper Functions
////////////////////////////

//! Used to clean up the application's data before exiting
static void prv_app_fetch_cleanup(AppFetchUIData *data) {
  PBL_LOG_DBG("App Fetch: prv_app_fetch_cleanup");
  if (data->fetch_event_info.handler) {
    event_service_client_unsubscribe(&data->fetch_event_info);
    data->fetch_event_info.handler = nullptr;
  }
  if (data->connect_event_info.handler) {
    event_service_client_unsubscribe(&data->connect_event_info);
    data->connect_event_info.handler = nullptr;
  }
}

//! Used when the app fetch process has failed
static void prv_app_fetch_failure(AppFetchUIData *data, uint8_t error_code) {
  PBL_LOG_WRN("App Fetch: prv_app_fetch_failure: %d", error_code);

  if (error_code == AppFetchResultUserCancelled) {
    app_window_stack_pop(true);
  }
  data->result = error_code;

  if ((watchface_get_default_install_id() == data->install_entry.install_id) &&
      app_install_entry_is_watchface(&data->install_entry)) {
    // We failed to fetch a watchface and it was our default.
    // Invalidate it and it will be reassigned to one that exists next time around.
    PBL_LOG_WRN("Default watchface fetch failed, setting INVALID as default");
    watchface_set_default_install_id(INSTALL_ID_INVALID);
  } else if ((worker_manager_get_default_install_id() == data->install_entry.install_id) &&
             app_install_entry_has_worker(&data->install_entry)) {
    // We failed to fetch a worker and it was our default.
    // Invalidate it and it will be reassigned to one that is launched next.
    PBL_LOG_WRN("Default worker fetch failed, setting INVALID as default");
    worker_manager_set_default_install_id(INSTALL_ID_INVALID);
  }

  data->done = true;
  prv_app_fetch_cleanup(data);
  prv_set_progress_failure(data);
}

//! App Fetch handler. Used for keeping track of progress and cleanup events
static void prv_app_fetch_event_handler(PebbleEvent *event, void *context) {
  AppFetchUIData *data = app_state_get_user_data();
  PebbleAppFetchEvent *af_event = (PebbleAppFetchEvent *)event;

  // We have starting the App Fetch Process
  if (af_event->type == AppFetchEventTypeStart) {
    PBL_LOG_DBG("App Fetch: Got the start event");

    // We have received a new progress event
  } else if (af_event->type == AppFetchEventTypeProgress) {
    progress_window_set_progress(&data->window, af_event->progress_percent);

    // We have finished the app fetch. Launching
  } else if (af_event->type == AppFetchEventTypeFinish) {
    data->done = true;
    progress_window_set_result_success(&data->window);
    prv_app_fetch_cleanup(data);

    // We received an error. Fail
  } else if (af_event->type == AppFetchEventTypeError) {
    prv_app_fetch_failure(data, af_event->error_code);
  }
}

// TODO: Use appropriate transitions to and from watchfaces or apps
static void prv_click_handler(ClickRecognizerRef recognizer, void *context) {
  AppFetchUIData *data = app_state_get_user_data();
  if (data->done) {
    app_window_stack_pop(true);
  } else {
    app_fetch_cancel(data->install_entry.install_id);
  }
}

static void config_provider(void *context) {
  window_single_click_subscribe(BUTTON_ID_BACK, prv_click_handler);
  window_single_click_subscribe(BUTTON_ID_UP, prv_click_handler);
  window_single_click_subscribe(BUTTON_ID_SELECT, prv_click_handler);
  window_single_click_subscribe(BUTTON_ID_DOWN, prv_click_handler);
}

#ifdef CONFIG_PLATFORM_XTEINKX4PRO
static void prv_reader_fetch_draw(Layer *layer, GContext *ctx) {
  AppFetchUIData *data = app_state_get_user_data();
  window_do_layer_update_proc(layer, ctx);
  if (data->window.state == ProgressWindowState_Result) {
    return;
  }
#ifdef CONFIG_READER_GREY
  const int width = layer->bounds.size.w;
  menu_cell_draw_reader_header(ctx, layer, width, pbl_i18n_get("Install app", data));
  if (data->done && data->result == AppFetchResultNoBluetooth) {
    const int mid = layer->bounds.size.h / 2;
    graphics_context_set_text_color(ctx, system_theme_get_fg_color());
    graphics_draw_text(ctx, data->install_entry.name, system_theme_get_font(TextStyleFont_Title),
                       GRect(20, mid - 90, width - 40, 80), GTextOverflowModeWordWrap,
                       GTextAlignmentCenter, nullptr);
    graphics_draw_text(
        ctx, pbl_i18n_get("Connect your phone, then open this app again to install it.", data),
        fonts_get_system_font(FONT_KEY_GOTHIC_18), GRect(44, mid, width - 88, 220),
        GTextOverflowModeWordWrap, GTextAlignmentCenter, nullptr);
    return;
  }
#endif
  const GRect bar = data->window.progress_layer.layer.frame;
  graphics_context_set_text_color(ctx, system_theme_get_fg_color());
  graphics_draw_text(ctx, data->install_entry.name, fonts_get_system_font(FONT_KEY_GOTHIC_28_BOLD),
                     GRect(20, bar.origin.y - 98, layer->bounds.size.w - 40, 76),
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, nullptr);
  graphics_draw_text(ctx, pbl_i18n_get("Installing…", data),
                     fonts_get_system_font(FONT_KEY_GOTHIC_18),
                     GRect(20, bar.origin.y + 34, layer->bounds.size.w - 40, 80),
                     GTextOverflowModeWordWrap, GTextAlignmentCenter, nullptr);
}
#endif

static void handle_init(void) {
  AppFetchUIData *data = app_zalloc_check(sizeof(AppFetchUIData));
  app_state_set_user_data(data);

  // get app args, copy them to app memory, and free the kernel buffer
  AppFetchUIArgs *temp_fetch_args = (AppFetchUIArgs *)process_manager_get_current_process_args();
  memcpy(&data->next_app_args, temp_fetch_args, sizeof(AppFetchUIArgs));
  pbl_free(temp_fetch_args);

  // Create and set up window
  progress_window_init(&data->window);
#ifdef CONFIG_READER_GREY
#ifdef CONFIG_TOUCH
  // This window can launch by metadata without a built-in install ID.
  app_touch_navigation_enable(true);
#endif
  // A synthetic progress tick costs a panel refresh even while waiting for the phone.
  prv_set_progress(data, 0);
#endif
#ifdef CONFIG_PLATFORM_XTEINKX4PRO
  Layer *root = window_get_root_layer(&data->window.window);
  layer_set_update_proc(root, prv_reader_fetch_draw);
  layer_set_frame(&data->window.progress_layer.layer,
                  &GRect(60, root->bounds.size.h / 2 - 8, root->bounds.size.w - 120, 16));
  progress_layer_set_corner_radius(&data->window.progress_layer, 5);
#endif
  progress_window_set_callbacks(&data->window,
                                (ProgressWindowCallbacks){
                                  .finished = prv_progress_window_finished,
                                },
                                data);
  window_set_click_config_provider((Window *)&data->window, config_provider);

  // retrieve data about the AppInstallId given
  if (!app_install_get_entry_for_install_id(data->next_app_args.app_id, &data->install_entry)) {
    PBL_LOG_ERR("App Fetch: Error getting entry for id: %" PRIu32 "", data->next_app_args.app_id);
    return;
  }

  AppFetchError prev_error = app_fetch_get_previous_error();
  if ((prev_error.id == data->next_app_args.app_id) &&
      (prev_error.error != AppFetchResultSuccess)) {
    prv_app_fetch_failure(data, prev_error.error);
    prv_set_progress(data, FAILURE_PERCENT);
  }

  // subscribe to PutBytes events
  if (!data->done) {
    data->fetch_event_info = (EventServiceInfo){
      .type = PEBBLE_APP_FETCH_EVENT,
      .handler = prv_app_fetch_event_handler,
    };
    event_service_client_subscribe(&data->fetch_event_info);
  }

  app_progress_window_push(&data->window);
}

static void handle_deinit(void) {
  AppFetchUIData *data = app_state_get_user_data();
  prv_app_fetch_cleanup(data);
  progress_window_deinit(&data->window);
  app_free(data);
  pbl_i18n_free_all(data);
}

static void s_main(void) {
  handle_init();

  app_event_loop();

  handle_deinit();
}

const PebbleProcessMd *app_fetch_ui_get_app_info() {
  static const PebbleProcessMdSystem s_app_md = {
    .common =
        {
          .main_func = s_main,
          .visibility = ProcessVisibilityHidden,
          // UUID: 674271bc-f4fa-4536-97f3-8849a5ba75a4
          .uuid =
              {0x67, 0x42, 0x71, 0xbc, 0xf4, 0xfa, 0x45, 0x36, 0x97, 0xf3, 0x88, 0x49, 0xa5, 0xba,
               0x75, 0xa4},
        },
    .name = "App Fetch",
  };
  return (const PebbleProcessMd *)&s_app_md;
}
