/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#ifdef CONFIG_READER_TYPED_REPLY

#include "reminder.h"

#include <stdio.h>
#include <string.h>

#include <pbl/kernel/time.h>
#include <pbl/services/clock.h>
#include <pbl/util/misc.h>

#include <applib/app.h>
#include <applib/app_malloc.h>
#include <applib/touch_service.h>
#include <applib/ui/menu_cell_layer.h>
#include <applib/ui/ui.h>
#include <apps/system/chat/x4_ios_keyboard.h>
#include <process_state/app_state/app_state.h>
#include <shell/system_theme.h>

enum {
  RowsTop = 284,
  RowHeight = 86,
  SetButton = -2,
  NoRow = -1
};

static const struct {
  const char *label;
  int minutes;
} s_delays[] = {
  {"5 minutes", 5}, {"15 minutes", 15}, {"30 minutes", 30},
  {"1 hour", 60},   {"3 hours", 180},   {"24 hours", 1440},
};

typedef struct {
  Window window;
  enum {
    Compose,
    PickDelay,
    Saved
  } screen;
  int selected;
  int pressed;
  bool error;
  time_t due;
  // Timeline titles are limited to 64 bytes.
  char text[65];
} ReaderReminder;

static void prv_dirty(void) {
  ReaderReminder *app = app_state_get_user_data();
  layer_mark_dirty(window_get_root_layer(&app->window));
}

static void prv_back(void) {
  ReaderReminder *app = app_state_get_user_data();
  if (app->screen == PickDelay) {
    app->screen = Compose;
    app->error = false;
    prv_dirty();
  } else {
    app_window_stack_pop_all(false);
  }
}

static void prv_next(void) {
  ReaderReminder *app = app_state_get_user_data();
  if (app->screen != Compose || !app->text[strspn(app->text, " ")]) {
    return;
  }
  app->screen = PickDelay;
  app->pressed = NoRow;
  prv_dirty();
}

static const char *prv_label(void) {
  return "Next";
}

static void prv_save(ReaderReminder *app, int row) {
  app->due = pbl_realtime() + s_delays[row].minutes * PBL_SEC_PER_MIN;
  app->error = !reminder_create(app->text, app->due);
  if (!app->error) {
    app->screen = Saved;
  }
  prv_dirty();
}

static void prv_text(GContext *ctx, const char *text, GRect rect, bool bold) {
  graphics_draw_text(ctx, text,
                     fonts_get_system_font(bold ? FONT_KEY_GOTHIC_18_BOLD : FONT_KEY_GOTHIC_18),
                     rect, GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, nullptr);
}

static void prv_draw(Layer *layer, GContext *ctx) {
  ReaderReminder *app = app_state_get_user_data();
  const GRect bounds = layer->bounds;
  const int width = bounds.size.w;
  graphics_context_set_fill_color(ctx, system_theme_get_bg_color());
  graphics_fill_rect(ctx, &bounds);
  const char *title = app->screen == Compose ? "Reminder"
                      : app->screen == Saved ? "Reminder set"
                      : app->error           ? "Save failed"
                                             : "Remind me in";
  menu_cell_draw_reader_header(ctx, layer, width, title);
  if (app->screen == Compose) {
    prv_text(ctx, "What should I remind you about?", GRect(24, 116, width - 48, 108), true);
    x4_ios_kb_draw(ctx, gcolor_equal(system_theme_get_bg_color(), GColorBlack));
    return;
  }
  graphics_draw_text(ctx, app->screen == Saved ? "Done" : "Set",
                     fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD), GRect(width - 106, 24, 86, 50),
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentRight, nullptr);
  prv_text(ctx, app->text, GRect(24, 104, width - 48, RowsTop - 112), false);
  if (app->screen == Saved) {
    char day[48], number[24], suffix[16], when[96];
    clock_get_friendly_date(day, sizeof(day), app->due);
    clock_get_time_number(number, sizeof(number), app->due);
    clock_get_time_word(suffix, sizeof(suffix), app->due);
    snprintf(when, sizeof(when), "%s %s%s%s", day, number, suffix[0] ? " " : "", suffix);
    prv_text(ctx, when, GRect(24, RowsTop, width - 48, 104), true);
    return;
  }
  for (int i = 0; i < (int)PBL_ARRAY_SIZE(s_delays); ++i) {
    int y = RowsTop + i * RowHeight;
    const bool selected = app->selected == i;
    graphics_context_set_fill_color(ctx, system_theme_get_fg_color());
    graphics_fill_rect(ctx, &GRect(0, y, width, selected ? RowHeight : 2));
    graphics_context_set_text_color(
        ctx, selected ? system_theme_get_bg_color() : system_theme_get_fg_color());
    prv_text(ctx, s_delays[i].label, GRect(24, y + 20, width - 48, 56), true);
    if (selected) {
      prv_text(ctx, "Selected", GRect(width - 158, y + 20, 150, 54), false);
    }
  }
}

static int prv_row(int y) {
  if (y < RowsTop || y >= RowsTop + RowHeight * (int)PBL_ARRAY_SIZE(s_delays)) {
    return NoRow;
  }
  return (y - RowsTop) / RowHeight;
}

static void prv_touch(const TouchEvent *event, void *context) {
  ReaderReminder *app = context;
  if (event->non_navigational || app_window_stack_get_top_window() != &app->window) {
    app->pressed = NoRow;
    return;
  }
  if (event->type == TouchEvent_Touchdown && event->x < READER_BACK_WIDTH &&
      event->y < READER_MENU_HEADER_HEIGHT) {
    prv_back();
    return;
  }
  if (app->screen == Compose) {
    x4_ios_kb_handle_touch(event);
  } else {
    int row = app->screen == PickDelay ? prv_row(event->y) : NoRow;
    if (event->x >= PBL_DISPLAY_WIDTH - 112 && event->y < READER_MENU_HEADER_HEIGHT) {
      row = SetButton;
    }
    if (event->type == TouchEvent_Touchdown) {
      app->pressed = row;
    } else if (row != app->pressed) {
      app->pressed = NoRow;
    } else if (event->type == TouchEvent_Liftoff && row != NoRow) {
      app->pressed = NoRow;
      if (row == SetButton) {
        if (app->screen == Saved) {
          prv_back();
        } else {
          prv_save(app, app->selected);
        }
      } else {
        app->selected = row;
        app->error = false;
        prv_dirty();
      }
    }
  }
}

static void prv_click(ClickRecognizerRef recognizer, void *context) {
  ReaderReminder *app = app_state_get_user_data();
  const ButtonId button = click_recognizer_get_button_id(recognizer);
  if (button == BUTTON_ID_BACK || app->screen == Saved) {
    prv_back();
  } else if (app->screen == Compose) {
    if (button == BUTTON_ID_SELECT) {
      x4_ios_kb_prepare_send();
      prv_next();
    }
  } else if (button == BUTTON_ID_SELECT) {
    prv_save(app, app->selected);
  } else {
    int row = app->selected + (button == BUTTON_ID_UP ? -1 : 1);
    if (row >= 0 && row < (int)PBL_ARRAY_SIZE(s_delays)) {
      app->selected = row;
      prv_dirty();
    }
  }
}

static void prv_clicks(void *context) {
  window_single_click_subscribe(BUTTON_ID_BACK, prv_click);
  window_single_click_subscribe(BUTTON_ID_SELECT, prv_click);
  window_single_click_subscribe(BUTTON_ID_UP, prv_click);
  window_single_click_subscribe(BUTTON_ID_DOWN, prv_click);
}

void reader_reminder_main(void) {
  ReaderReminder *app = app_zalloc_check(sizeof(*app));
  app_state_set_user_data(app);
  app->selected = 3;
  window_init(&app->window, WINDOW_NAME("Reminder"));
  window_set_click_config_provider(&app->window, prv_clicks);
  layer_set_update_proc(window_get_root_layer(&app->window), prv_draw);
  const X4IosKbCallbacks callbacks = {
    .on_dirty = prv_dirty,
    .on_close = prv_back,
    .on_send = prv_next,
    .return_label = prv_label,
    .reply = true,
  };
  x4_ios_kb_open(app->text, sizeof(app->text), "Reminder", "", &callbacks);
  app_touch_navigation_enable(false);
  touch_service_subscribe(prv_touch, app);
  app_window_stack_push(&app->window, false);
  app_event_loop();
  touch_service_unsubscribe();
  x4_ios_kb_close();
  app_free(app);
}

#endif
