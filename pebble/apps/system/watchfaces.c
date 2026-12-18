/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "watchfaces.h"

#include <pbl/i18n/i18n.h>

#include <applib/app.h>
#include <applib/app_malloc.h>
#include <applib/ui/app_window_stack.h>
#include <applib/ui/dialogs/simple_dialog.h>
#include <applib/ui/menu_layer.h>
#include <applib/ui/ui.h>
#include <applib/ui/window.h>
#include <process_management/app_manager.h>
#include <process_management/app_menu_data_source.h>
#include <process_state/app_state/app_state.h>
#include <resource/resource_ids.auto.h>
#include <shell/normal/app_idle_timeout.h>
#include <shell/normal/watchface.h>
#include <shell/prefs.h>
#include <shell/system_theme.h>

typedef struct SettingsWatchfacesData {
  Window window;
  MenuLayer menu_layer;
  AppMenuDataSource data_source;
  AppInstallId active_watchface_id;
} SettingsWatchfacesData;

////////////////////
// AppMenuDataSource callbacks

static bool prv_app_filter_callback(struct AppMenuDataSource *source, AppInstallEntry *entry) {
  if (app_install_entry_is_hidden(entry)) {
    return false;
  }
  if (app_install_entry_is_watchface(entry)) {
    return true; // Only watchfaces
  }
  return false;
}

//////////////
// MenuLayer callbacks

static uint16_t prv_transform_index(AppMenuDataSource *data_source, uint16_t original_index,
                                    void *context) {
#ifdef CONFIG_SHELL_SDK
  // We want the newest installed developer app to appear at the top
  // This works at the moment because there is only one system watchface, TicToc
  return app_menu_data_source_get_count(data_source) - 1 - original_index;
#else
  return original_index;
#endif
}

static void select_callback(MenuLayer *menu_layer, MenuIndex *cell_index, void *context) {
  SettingsWatchfacesData *data = context;
  const AppMenuNode *app_node =
      app_menu_data_source_get_node_at_index(&data->data_source, cell_index->row);

  // NOTE: The default watchface is not set here in case the app fetch fails.
  menu_layer_reload_data(menu_layer);
  app_manager_put_launch_app_event(&(AppLaunchEventConfig){
    .id = app_node->install_id,
    .common.reason = APP_LAUNCH_USER,
    .common.button = BUTTON_ID_SELECT,
  });
}

#ifdef CONFIG_PLATFORM_XTEINKX4PRO
static int16_t get_cell_height_callback(struct MenuLayer *menu_layer, MenuIndex *cell_index,
                                        void *context) {
  return PBL_MAX(82,
                 fonts_get_font_height(system_theme_get_font(TextStyleFont_MenuCellTitle)) + 28);
}
#elif PBL_ROUND
static int16_t get_cell_height_callback(struct MenuLayer *menu_layer, MenuIndex *cell_index,
                                        void *context) {
  const int16_t focused_cell_height =
      (system_theme_get_content_size() == PreferredContentSizeExtraLarge)
          ? 100
          : MENU_CELL_ROUND_FOCUSED_TALL_CELL_HEIGHT;
  if (menu_layer_is_index_selected(menu_layer, cell_index)) {
    return focused_cell_height;
  }
#if PBL_DISPLAY_HEIGHT >= 200
  return ((PBL_DISPLAY_HEIGHT - STATUS_BAR_LAYER_HEIGHT * 2) - focused_cell_height) / 4;
#else
  return MENU_CELL_ROUND_UNFOCUSED_SHORT_CELL_HEIGHT;
#endif
}
#endif

static uint16_t get_num_rows_callback(struct MenuLayer *menu_layer, uint16_t section_index,
                                      void *context) {
  SettingsWatchfacesData *data = context;
  return app_menu_data_source_get_count(&data->data_source);
}

static void draw_row_callback(GContext *ctx, const Layer *cell_layer, MenuIndex *cell_index,
                              void *context) {
  SettingsWatchfacesData *data = context;
  AppMenuNode *node = app_menu_data_source_get_node_at_index(&data->data_source, cell_index->row);
  GBitmap *bitmap = app_menu_data_source_get_node_icon(&data->data_source, node);
#ifdef CONFIG_PLATFORM_XTEINKX4PRO
  menu_cell_draw_reader_selection(ctx, cell_layer);
  const bool active = data->active_watchface_id == node->install_id;
  const GColor ink = system_theme_get_fg_color();
  const GRect bounds = cell_layer->bounds;
  const int mid = bounds.size.h / 2;
  if (bitmap) {
    const GSize size = gbitmap_get_bounds(bitmap).size;
    graphics_context_set_compositing_mode(
        ctx, gbitmap_get_format(bitmap) == GBitmapFormat1Bit ? GCompOpTint : GCompOpSet);
    graphics_context_set_tint_color(ctx, ink);
    graphics_draw_bitmap_in_rect(ctx, bitmap,
                                 &GRect(53 - size.w / 2, mid - size.h / 2, size.w, size.h));
  }
  const GFont font = system_theme_get_font(TextStyleFont_MenuCellTitle);
  const int height = fonts_get_font_height(font);
  const int top = mid - height / 2 - fonts_get_font_cap_offset(font);
  graphics_context_set_text_color(ctx, ink);
  graphics_draw_text(ctx, node->name, font,
                     GRect(86, top, bounds.size.w - (active ? 168 : 126), height + 6),
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, nullptr);
  if (active) {
    const int x = bounds.size.w - 52;
    graphics_context_set_fill_color(ctx, ink);
    graphics_fill_circle(ctx, GPoint(x, mid), 18);
    graphics_context_set_stroke_color(ctx, system_theme_get_bg_color());
    graphics_context_set_stroke_width(ctx, 4);
    graphics_draw_line(ctx, GPoint(x - 9, mid), GPoint(x - 3, mid + 6));
    graphics_draw_line(ctx, GPoint(x - 3, mid + 6), GPoint(x + 9, mid - 6));
    graphics_context_set_stroke_width(ctx, 1);
  }
#else
  const char *subtitle =
      (data->active_watchface_id == node->install_id) ? pbl_i18n_get("Active", data) : nullptr;

  const GCompOp op = (gbitmap_get_format(bitmap) == GBitmapFormat1Bit) ? GCompOpTint : GCompOpSet;
  graphics_context_set_compositing_mode(ctx, op);

#if PBL_ROUND
  // used for a fish-eye effect in the menus, also conveniently prevents us from clipping
  // during the animation
  const bool selected = (cell_index->row == data->menu_layer.selection.index.row);
  const GFont title_font =
      system_theme_get_font(selected ? TextStyleFont_MenuCellTitle : TextStyleFont_Header);
#else
  const GFont title_font = nullptr;
#endif
  menu_cell_basic_draw_custom(ctx, cell_layer, title_font, node->name, nullptr, nullptr, nullptr,
                              subtitle, bitmap, false, GTextOverflowModeTrailingEllipsis);
#endif
}

///////////////////
// Window callbacks

static void prv_window_appear(Window *window) {
  SettingsWatchfacesData *data = (SettingsWatchfacesData *)window_get_user_data(window);

  // Select the currently active watchface:
  data->active_watchface_id = watchface_get_default_install_id();
  const uint16_t row = app_menu_data_source_get_index_of_app_with_install_id(
      &data->data_source, data->active_watchface_id);
  const bool animated = false;
  menu_layer_set_selected_index(&data->menu_layer, MenuIndex(0, row), MenuRowAlignCenter, animated);
}

static void prv_reload_menu_data(void *data) {
  menu_layer_reload_data(data);
}

#ifdef CONFIG_PLATFORM_XTEINKX4PRO
static void prv_draw_header(Layer *layer, GContext *ctx) {
  window_do_layer_update_proc(layer, ctx);
  menu_cell_draw_reader_header(
      ctx, layer, layer->bounds.size.w,
      pbl_i18n_get("Watchfaces", window_get_user_data(layer_get_window(layer))));
}
#endif

static void prv_window_load(Window *window) {
  SettingsWatchfacesData *data = window_get_user_data(window);

  MenuLayer *menu_layer = &data->menu_layer;
  GRect menu_layer_frame = PBL_IF_RECT_ELSE(
      window->layer.bounds, grect_inset_internal(window->layer.bounds, 0, STATUS_BAR_LAYER_HEIGHT));
#ifdef CONFIG_PLATFORM_XTEINKX4PRO
  layer_set_update_proc(&window->layer, prv_draw_header);
  menu_layer_frame = grect_inset(menu_layer_frame, GEdgeInsets(READER_MENU_HEADER_HEIGHT, 0, 0, 0));
#endif
  menu_layer_init(menu_layer, &menu_layer_frame);
  app_menu_data_source_init(&data->data_source,
                            &(AppMenuDataSourceCallbacks){
                              .changed = prv_reload_menu_data,
                              .filter = prv_app_filter_callback,
                              .transform_index = prv_transform_index,
                            },
                            &data->menu_layer);

  app_menu_data_source_enable_icons(&data->data_source,
                                    RESOURCE_ID_MENU_LAYER_GENERIC_WATCHFACE_ICON);

  menu_layer_set_callbacks(menu_layer, data,
                           &(MenuLayerCallbacks){
#if PBL_ROUND || defined(CONFIG_PLATFORM_XTEINKX4PRO)
                             .get_cell_height = get_cell_height_callback,
#endif
                             .get_num_rows = get_num_rows_callback,
                             .draw_row = draw_row_callback,
                             .select_click = select_callback,
                           });
#if PBL_COLOR
  menu_layer_set_highlight_colors(&data->menu_layer, GColorJazzberryJam, GColorWhite);
#endif
  menu_layer_set_click_config_onto_window(menu_layer, window);
  menu_layer_set_scroll_wrap_around(menu_layer, shell_prefs_get_menu_scroll_wrap_around_enable());
  menu_layer_set_scroll_vibe_on_wrap(
      menu_layer, shell_prefs_get_menu_scroll_vibe_behavior() == MenuScrollVibeOnWrapAround);
  menu_layer_set_scroll_vibe_on_blocked(
      menu_layer, shell_prefs_get_menu_scroll_vibe_behavior() == MenuScrollVibeOnLocked);
  layer_add_child(&window->layer, menu_layer_get_layer(menu_layer));
}

static void prv_window_unload(Window *window) {
  SettingsWatchfacesData *data = window_get_user_data(window);
  menu_layer_deinit(&data->menu_layer);
  app_menu_data_source_deinit(&data->data_source);

  pbl_i18n_free_all(data);
}

static void handle_init(void) {
  SettingsWatchfacesData *data = app_malloc_check(sizeof(SettingsWatchfacesData));

  *data = (SettingsWatchfacesData){};
  app_state_set_user_data(data);

  Window *window = &data->window;
  window_init(window, WINDOW_NAME("Watchfaces"));
  window_set_user_data(window, data);
  window_set_window_handlers(window, &(WindowHandlers){
                                       .load = prv_window_load,
                                       .appear = prv_window_appear,
                                       .unload = prv_window_unload,
                                     });
  const bool animated = true;
  app_window_stack_push(window, animated);
}

////////////////////
// App boilerplate

static void s_main(void) {
  handle_init();
  app_idle_timeout_start(APP_IDLE_TIMEOUT_MENU_MS);

  app_event_loop();
}

const PebbleProcessMd *watchfaces_get_app_info() {
  static const PebbleProcessMdSystem s_app_md = {
    .common =
        {
          .main_func = s_main,
          // UUID: 18e443ce-38fd-47c8-84d5-6d0c775fbe55
          .uuid =
              {0x18, 0xe4, 0x43, 0xce, 0x38, 0xfd, 0x47, 0xc8, 0x84, 0xd5, 0x6d, 0x0c, 0x77, 0x5f,
               0xbe, 0x55},
        },
    .name = pbl_i18n_noop("Watchfaces"),
    .icon_resource_id = RESOURCE_ID_WATCHFACES_APP_GLANCE,
  };
  return (const PebbleProcessMd *)&s_app_md;
}
