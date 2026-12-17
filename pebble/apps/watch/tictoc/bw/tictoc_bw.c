/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <locale.h>
#include <stdio.h>
#include <time.h>

#include <pbl/i18n/i18n.h>
#include <pbl/services/clock.h>
#include <pbl/services/time.h>

#include <applib/app.h>
#include <applib/app_malloc.h>
#include <applib/battery_state_service.h>
#include <applib/tick_timer_service.h>
#include <applib/ui/ui.h>
#include <applib/unobstructed_area_service.h>
#include <process_state/app_state/app_state.h>

#if defined(CONFIG_READER_GREY) && defined(CONFIG_SHELL_NORMAL) && defined(CONFIG_TOUCH)
#define READER_HOME
#include <pbl/kernel/time.h>
#include <pbl/services/light.h>
#include <pbl/util/math.h>

#include <applib/app_focus_service.h>
#include <applib/connection_service.h>
#include <applib/event_service_client.h>
#include <apps/system/launcher/default/reader_battery.h>
#include <apps/system/launcher/default/reader_light.h>
#include <apps/system/launcher/launcher.h>
#include <apps/system_app_ids.h>
#include <process_management/app_manager.h>
#include <shell/prefs.h>
#include <syscall/syscall.h>
#endif

typedef struct {
  Window window;
  TextLayer text_date_layer;
  TextLayer text_time_layer;
  Layer line_layer;
#ifdef CONFIG_READER_GREY
  char weekday[48];
  char meridiem[12];
#ifdef READER_HOME
  BatteryChargeState battery;
  bool connected;
  EventServiceInfo touch;
  GPoint down;
  uint64_t down_ticks;
  bool tracking;
#endif
#endif
  char time_text[6];
  char date_text[32];
} TicTocData;

#ifdef READER_HOME
static const AppInstallId s_shortcuts[] = {
  APP_ID_LAUNCHER_MENU,
  APP_ID_NOTIFICATIONS,
#ifdef CONFIG_CROSSPOINT_READER
  APP_ID_CROSSPOINT,
#else
  APP_ID_SETTINGS,
#endif
};

static GRect prv_shortcut_rect(GRect bounds, int index) {
  if (bounds.size.h < 560) {
    return GRectZero;
  }
  const int width = bounds.size.w / PBL_ARRAY_SIZE(s_shortcuts);
  return GRect(index * width + 4, bounds.size.h - 135, width - 8, 120);
}

static const char *prv_draw_shortcut_icon(GContext *ctx, GPoint center, AppInstallId app,
                                          void *owner) {
  const int x = center.x;
  const int y = center.y;
  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_context_set_stroke_color(ctx, GColorBlack);
  graphics_context_set_stroke_width(ctx, 4);
  switch (app) {
    case APP_ID_LAUNCHER_MENU:
      for (int i = 0; i < 4; i++) {
        graphics_fill_round_rect(ctx, &GRect(x - 22 + 25 * (i % 2), y - 22 + 25 * (i / 2), 19, 19),
                                 5, GCornersAll);
      }
      return pbl_i18n_get("Apps", owner);
    case APP_ID_NOTIFICATIONS:
      graphics_draw_round_rect(ctx, &GRect(x - 25, y - 18, 50, 36), 6);
      graphics_draw_line(ctx, GPoint(x - 23, y - 14), GPoint(x, y + 3));
      graphics_draw_line(ctx, GPoint(x, y + 3), GPoint(x + 23, y - 14));
      return pbl_i18n_get("Inbox", owner);
#ifdef CONFIG_CROSSPOINT_READER
    case APP_ID_CROSSPOINT:
      graphics_draw_round_rect(ctx, &GRect(x - 25, y - 19, 25, 38), 5);
      graphics_draw_round_rect(ctx, &GRect(x, y - 19, 25, 38), 5);
      graphics_draw_line(ctx, GPoint(x, y - 14), GPoint(x, y + 22));
      return pbl_i18n_get("Read", owner);
#else
    case APP_ID_SETTINGS:
      for (int i = -1; i <= 1; i++) {
        const int row = y + 15 * i;
        graphics_draw_line(ctx, GPoint(x - 22, row), GPoint(x + 22, row));
        graphics_fill_circle(ctx, GPoint(x + (i ? -9 : 9), row), 6);
      }
      return pbl_i18n_get("Settings", owner);
#endif
    default:
      return "";
  }
}

static void prv_draw_shortcuts(GContext *ctx, Layer *layer, GRect bounds) {
  const GFont font = fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD);
  graphics_context_set_text_color(ctx, GColorBlack);
  for (unsigned i = 0; i < PBL_ARRAY_SIZE(s_shortcuts); i++) {
    const GRect rect = prv_shortcut_rect(bounds, i);
    if (!rect.size.h) {
      return;
    }
    const GPoint center = GPoint(rect.origin.x + rect.size.w / 2, rect.origin.y + 39);
    const char *label = prv_draw_shortcut_icon(ctx, center, s_shortcuts[i], layer);
    graphics_context_set_stroke_width(ctx, 1);
    if (i) {
      graphics_draw_line(ctx, GPoint(rect.origin.x - 4, rect.origin.y + 15),
                         GPoint(rect.origin.x - 4, rect.origin.y + 100));
    }
    graphics_draw_text(ctx, label, font, GRect(rect.origin.x, rect.origin.y + 69, rect.size.w, 46),
                       GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, nullptr);
  }
}

static void prv_handle_home_touch(PebbleEvent *event, void *context) {
  TicTocData *data = context;
  const TouchEvent touch = event->touch.event;
  const GPoint point = GPoint(touch.x, touch.y);
  if (touch.non_navigational || !sys_touch_nav_enabled() || !sys_touch_service_is_enabled()) {
    data->tracking = false;
    return;
  }
  // Recover acquisition time when a panel refresh queued both events before this callback.
  const uint64_t now = sys_get_ticks();
  const uint64_t ticks = now - (uint16_t)(now - touch.sample_ticks);
  if (touch.type == TouchEvent_Touchdown) {
    data->tracking = true;
    data->down = point;
    data->down_ticks = ticks;
    return;
  }
  if (!data->tracking) {
    return;
  }
  if (PBL_ABS(point.x - data->down.x) > 18 || PBL_ABS(point.y - data->down.y) > 18) {
    data->tracking = false;
    return;
  }
  if (touch.type != TouchEvent_Liftoff) {
    return;
  }
  data->tracking = false;
  // Ignore single-sample glitches, prolonged contact and gestures delayed by a modal.
  const uint64_t duration = ticks - data->down_ticks;
  if (duration < PBL_TICK_HZ * 12 / 1000 || duration > PBL_TICK_HZ * 350 / 1000 ||
      now - ticks > PBL_TICK_HZ / 2) {
    return;
  }
  GRect bounds;
  layer_get_unobstructed_bounds(&data->line_layer, &bounds);
  const GRect light = reader_light_target(bounds.size.w);
  if (grect_contains_point(&light, &data->down) && grect_contains_point(&light, &point)) {
    light_toggle_enabled();
    layer_mark_dirty(&data->line_layer);
    return;
  }
  for (unsigned i = 0; i < PBL_ARRAY_SIZE(s_shortcuts); i++) {
    const GRect rect = prv_shortcut_rect(bounds, i);
    if (grect_contains_point(&rect, &data->down) && grect_contains_point(&rect, &point)) {
      static const LauncherMenuArgs args = {.reset_scroll = true};
      app_manager_put_launch_app_event(&(AppLaunchEventConfig){
        .id = s_shortcuts[i],
        .common.reason = APP_LAUNCH_USER,
        .common.button = BUTTON_ID_SELECT,
        .common.args = s_shortcuts[i] == APP_ID_LAUNCHER_MENU ? &args : nullptr,
      });
      return;
    }
  }
}

static void prv_battery_changed(BatteryChargeState battery) {
  TicTocData *data = app_state_get_user_data();
  // Ordinary percentage changes ride the next clock refresh. Keep cable
  // transitions and low battery warnings visible immediately.
  const BatteryChargeState previous = data->battery;
  data->battery = battery;
  if (reader_battery_needs_refresh(previous, battery)) {
    layer_mark_dirty(&data->line_layer);
  }
}

static void prv_connection_changed(bool connected) {
  TicTocData *data = app_state_get_user_data();
  if (connected != data->connected) {
    data->connected = connected;
    layer_mark_dirty(&data->line_layer);
  }
}
#endif

static void prv_line_layer_update_callback(Layer *me, GContext *ctx) {
  GRect bounds;
  layer_get_bounds(me, &bounds);
  GRect unobstructed_bounds;
  layer_get_unobstructed_bounds(me, &unobstructed_bounds);

#ifdef CONFIG_READER_GREY
  graphics_context_set_fill_color(ctx, GColorBlack);
  const int mid = unobstructed_bounds.size.h / 2;
  const int width = bounds.size.w;
  graphics_context_set_text_color(ctx, GColorBlack);
  TicTocData *data = app_state_get_user_data();
  const GFont caption = fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD);
  graphics_draw_text(ctx, data->weekday, caption, GRect(12, mid - 149, width - 24, 46),
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, nullptr);
  graphics_fill_rect(ctx, &GRect(72, mid - 24, width - 144, 3));
  if (data->meridiem[0]) {
    const int right = (width + text_layer_get_content_size(ctx, &data->text_time_layer).w) / 2;
    graphics_draw_text(ctx, data->meridiem, caption,
                       GRect(right + 12, mid + 30, width - right - 16, 48),
                       GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, nullptr);
  }
  if (mid < 184) {
    return;
  }
#ifdef READER_HOME
  const BatteryChargeState battery = data->battery;
#else
  const BatteryChargeState battery = battery_state_service_peek();
#endif
  const int x = 24, y = 29;
  graphics_fill_round_rect(ctx, &GRect(x, y, 40, 22), 4, GCornersAll);
  graphics_fill_rect(ctx, &GRect(x + 40, y + 7, 3, 8));
  graphics_context_set_fill_color(ctx, GColorWhite);
  graphics_fill_rect(ctx, &GRect(x + 3, y + 3, 34, 16));
  graphics_context_set_fill_color(ctx, GColorBlack);
  const int fill = 30 * battery.charge_percent / 100;
  if (fill) {
    graphics_fill_rect(ctx, &GRect(x + 5, y + 5, fill, 12));
  }
  char percent[8];
  snprintf(percent, sizeof(percent), "%u%%", (unsigned)battery.charge_percent);
  graphics_draw_text(ctx, percent, fonts_get_system_font(FONT_KEY_GOTHIC_14),
                     GRect(x + 53, y - 7, 76, 42), GTextOverflowModeTrailingEllipsis,
                     GTextAlignmentLeft, nullptr);
  if (battery.is_charging) {
    graphics_context_set_stroke_color(ctx, GColorBlack);
    graphics_context_set_stroke_width(ctx, 3);
    graphics_draw_line(ctx, GPoint(158, y - 1), GPoint(146, y + 11));
    graphics_draw_line(ctx, GPoint(146, y + 11), GPoint(158, y + 11));
    graphics_draw_line(ctx, GPoint(158, y + 11), GPoint(146, y + 24));
    graphics_context_set_stroke_width(ctx, 1);
  }
#ifdef READER_HOME
  graphics_context_set_stroke_color(ctx, GColorBlack);
  graphics_context_set_stroke_width(ctx, 3);
  graphics_draw_round_rect(ctx, &GRect(201, 23, 22, 34), 4);
  graphics_draw_line(ctx, GPoint(209, 51), GPoint(215, 51));
  if (!data->connected) {
    graphics_context_set_stroke_color(ctx, GColorWhite);
    graphics_context_set_stroke_width(ctx, 9);
    graphics_draw_line(ctx, GPoint(195, 23), GPoint(229, 57));
    graphics_context_set_stroke_width(ctx, 3);
    graphics_context_set_stroke_color(ctx, GColorBlack);
    graphics_draw_line(ctx, GPoint(195, 23), GPoint(229, 57));
  }
  graphics_context_set_stroke_width(ctx, 1);
  if (sys_touch_nav_enabled() && sys_touch_service_is_enabled()) {
    reader_light_draw(me, ctx, backlight_is_enabled() ? (int)backlight_get_intensity() : -1);
    prv_draw_shortcuts(ctx, me, unobstructed_bounds);
  } else if (unobstructed_bounds.size.h >= 560) {
    const int top = unobstructed_bounds.size.h - 142;
    const char *status = sys_touch_service_is_enabled() ? pbl_i18n_get("Touch navigation off", me)
                                                        : pbl_i18n_get("Touch off", me);
#ifdef CONFIG_READER_THREE_BUTTON
    const char *hint = pbl_i18n_get("Press Power for Apps\nHold Power 1s to select", me);
#else
    const char *hint = pbl_i18n_get("Press Home for Apps", me);
#endif
    graphics_context_set_text_color(ctx, GColorBlack);
    graphics_draw_text(ctx, status, fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD),
                       GRect(16, top, bounds.size.w - 32, 48), GTextOverflowModeTrailingEllipsis,
                       GTextAlignmentCenter, nullptr);
    graphics_draw_text(ctx, hint, fonts_get_system_font(FONT_KEY_GOTHIC_14),
                       GRect(16, top + 49, bounds.size.w - 32, 88), GTextOverflowModeWordWrap,
                       GTextAlignmentCenter, nullptr);
  }
#endif
#else
  // Calculate how much we need to shift up
  int16_t obstruction = bounds.size.h - unobstructed_bounds.size.h;
  int16_t extra_shift = obstruction > 0 ? 10 : 0;
  int16_t line_y = 97 - obstruction + extra_shift;

  graphics_context_set_stroke_color(ctx, GColorWhite);
  graphics_draw_line(ctx, GPoint(8, line_y), GPoint(131, line_y));
  graphics_draw_line(ctx, GPoint(8, line_y + 1), GPoint(131, line_y + 1));
#endif
}

static void prv_update_layer_positions(void) {
  TicTocData *data = app_state_get_user_data();
  Layer *window_layer = window_get_root_layer(&data->window);

  GRect bounds;
  layer_get_bounds(window_layer, &bounds);
  GRect unobstructed_bounds;
  layer_get_unobstructed_bounds(window_layer, &unobstructed_bounds);

#ifdef CONFIG_READER_GREY
  const int mid = unobstructed_bounds.size.h / 2;
  layer_set_frame(&data->text_date_layer.layer, &GRect(16, mid - 100, bounds.size.w - 32, 60));
  layer_set_frame(&data->text_time_layer.layer, &GRect(16, mid - 34, bounds.size.w - 32, 130));
#else
  // Calculate how much we need to shift up (maintains spacing between elements)
  int16_t obstruction = bounds.size.h - unobstructed_bounds.size.h;
  // Add extra shift when obstructed to reduce bottom padding
  int16_t extra_shift = obstruction > 0 ? 10 : 0;

  GRect date_frame;
  layer_get_frame(&data->text_date_layer.layer, &date_frame);
  date_frame.origin.y = 68 - obstruction + extra_shift;
  layer_set_frame(&data->text_date_layer.layer, &date_frame);

  GRect time_frame;
  layer_get_frame(&data->text_time_layer.layer, &time_frame);
  time_frame.origin.y = 92 - obstruction + extra_shift;
  layer_set_frame(&data->text_time_layer.layer, &time_frame);
#endif

  layer_mark_dirty(&data->line_layer);
}

static void prv_unobstructed_area_change_handler(AnimationProgress progress, void *context) {
  prv_update_layer_positions();
}

static void prv_minute_tick_handler(struct pbl_tm *tick_time, TimeUnits units_changed) {
  TicTocData *data = app_state_get_user_data();

#ifdef CONFIG_READER_GREY
  data->meridiem[0] = '\0';
  if (!clock_is_24h_style()) {
    pbl_strftime_r(data->meridiem, sizeof(data->meridiem), "%p", tick_time);
  }
  pbl_strftime_r(data->weekday, sizeof(data->weekday), "%A", tick_time);
  layer_mark_dirty(&data->line_layer);
#endif
  pbl_strftime_r(data->date_text, sizeof(data->date_text), pbl_i18n_get("%B %e", data), tick_time);
  text_layer_set_text(&data->text_date_layer, data->date_text);

  pbl_strftime_r(data->time_text, sizeof(data->time_text), clock_is_24h_style() ? "%R" : "%I:%M",
                 tick_time);

  // Handle lack of non-padded hour format string for twelve hour clock.
  char *start_time_text = data->time_text;
  if (!clock_is_24h_style() && (data->time_text[0] == '0')) {
    start_time_text++;
  }

  text_layer_set_text(&data->text_time_layer, start_time_text);
}

static void prv_refresh_clock(bool in_focus) {
  if (!in_focus) {
    return;
  }
  struct pbl_tm time_struct;
  clock_get_time_tm(&time_struct);
  prv_minute_tick_handler(&time_struct, MINUTE_UNIT);
}

static void prv_deinit(void) {
  TicTocData *data = app_state_get_user_data();
  app_unobstructed_area_service_unsubscribe();
  tick_timer_service_unsubscribe();
#ifdef READER_HOME
  app_focus_service_unsubscribe();
  connection_service_unsubscribe();
  battery_state_service_unsubscribe();
  event_service_client_unsubscribe(&data->touch);
  pbl_i18n_free_all(&data->line_layer);
#endif
  pbl_i18n_free_all(data);
  app_free(data);
}

static void prv_init(void) {
  TicTocData *data = app_zalloc_check(sizeof(TicTocData));
  app_state_set_user_data(data);
  setlocale(LC_ALL, "");

  window_init(&data->window, WINDOW_NAME("TicToc"));
  window_set_background_color(&data->window, GColorBlack);

  text_layer_init(&data->text_date_layer,
                  &GRect(8, 68, PBL_DISPLAY_WIDTH - 8, PBL_DISPLAY_HEIGHT - 68));
  text_layer_set_text_color(&data->text_date_layer, GColorWhite);
  text_layer_set_background_color(&data->text_date_layer, GColorClear);
  text_layer_set_font(&data->text_date_layer, fonts_get_system_font(FONT_KEY_ROBOTO_CONDENSED_21));
  layer_add_child(&data->window.layer, &data->text_date_layer.layer);

  text_layer_init(&data->text_time_layer,
                  &GRect(7, 92, PBL_DISPLAY_WIDTH - 7, PBL_DISPLAY_HEIGHT - 92));
  text_layer_set_text_color(&data->text_time_layer, GColorWhite);
  text_layer_set_background_color(&data->text_time_layer, GColorClear);
  text_layer_set_font(&data->text_time_layer,
                      fonts_get_system_font(FONT_KEY_ROBOTO_BOLD_SUBSET_49));
#ifdef CONFIG_READER_GREY
  window_set_background_color(&data->window, GColorWhite);
  text_layer_set_text_color(&data->text_date_layer, GColorBlack);
  text_layer_set_text_color(&data->text_time_layer, GColorBlack);
  text_layer_set_text_alignment(&data->text_date_layer, GTextAlignmentCenter);
  text_layer_set_text_alignment(&data->text_time_layer, GTextAlignmentCenter);
  text_layer_set_font(&data->text_date_layer, fonts_get_system_font(FONT_KEY_GOTHIC_28));
  text_layer_set_font(&data->text_time_layer, fonts_get_system_font(FONT_KEY_READER_CLOCK_104));
#endif
  layer_add_child(&data->window.layer, &data->text_time_layer.layer);

  layer_init(&data->line_layer, &data->window.layer.frame);
  data->line_layer.update_proc = &prv_line_layer_update_callback;
  layer_add_child(&data->window.layer, &data->line_layer);

#ifdef READER_HOME
  battery_state_service_subscribe(prv_battery_changed);
  data->battery = battery_state_service_peek();
  connection_service_subscribe(
      (ConnectionHandlers){.pebble_app_connection_handler = prv_connection_changed});
  data->connected = connection_service_peek_pebble_app_connection();
  // The built-in home controls are system navigation. Third-party faces cannot subscribe to taps.
  data->touch = (EventServiceInfo){
    .type = PEBBLE_TOUCH_EVENT,
    .handler = prv_handle_home_touch,
    .context = data
  };
  event_service_client_subscribe(&data->touch);
#endif
  tick_timer_service_subscribe(MINUTE_UNIT, prv_minute_tick_handler);

#ifdef READER_HOME
  app_focus_service_subscribe(prv_refresh_clock);
#endif
  prv_refresh_clock(true);

  app_window_stack_push(&data->window, true);

  // Subscribe to unobstructed area changes
  UnobstructedAreaHandlers unobstructed_handlers = {.change = prv_unobstructed_area_change_handler};
  app_unobstructed_area_service_subscribe(unobstructed_handlers, nullptr);

  // Set initial positions based on unobstructed area
  prv_update_layer_positions();
}

void tictoc_main(void) {
  prv_init();
  app_event_loop();
  prv_deinit();
}
