/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "option_menu.h"

#include "menu.h"

#include <pbl/i18n/i18n.h>

#include <applib/app_malloc.h>

#ifdef CONFIG_PLATFORM_XTEINKX4PRO
#include "notifications_private.h"

#include <applib/fonts/fonts.h>
#include <applib/graphics/text.h>
#include <shell/system_theme.h>

uint16_t settings_text_size_height(OptionMenu *menu, uint16_t row, bool selected, void *context) {
  return 112;
}

void settings_draw_text_size(OptionMenu *menu, GContext *ctx, const Layer *cell, const GRect *frame,
                             uint32_t row, bool selected, void *context) {
  SettingsOptionMenuData *data = context;
  const PreferredContentSize size = row < SettingsContentSizeCount
                                        ? settings_content_size_to_preferred_size(row)
                                        : system_theme_get_content_size();
  // The fourth notification option follows the system and needs room for its longer label.
  const TextStyleFont role =
      data->num_rows == SettingsContentSizeCount || row == SettingsContentSizeCount
          ? TextStyleFont_MenuCellTitle
          : TextStyleFont_Body;
  const GFont font = system_theme_get_font_for_size(size, role);
  GRect box = *frame;
  box.origin.y += (box.size.h - fonts_get_font_height(font)) / 2 - fonts_get_font_cap_offset(font);
  graphics_draw_text(ctx, pbl_i18n_get(data->rows[row], menu), font, box,
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, nullptr);
}
#endif

static void prv_menu_unload(OptionMenu *option_menu, void *context) {
  SettingsOptionMenuData *data = context;
  if (data->callbacks.unload) {
    data->callbacks.unload(option_menu, data);
  }
  option_menu_destroy(option_menu);
  pbl_i18n_free_all(option_menu);
  app_free(context);
}

static uint16_t prv_menu_get_num_rows(OptionMenu *option_menu, void *context) {
  return ((SettingsOptionMenuData *)context)->num_rows;
}

static void prv_menu_draw_row(OptionMenu *option_menu, GContext *ctx, const Layer *cell_layer,
                              const GRect *cell_frame, uint32_t row, bool selected, void *context) {
  SettingsOptionMenuData *data = context;
  const char *title = pbl_i18n_get(data->rows[row], option_menu);
  option_menu_system_draw_row(option_menu, ctx, cell_layer, cell_frame, title, selected, context);
}

static uint16_t prv_menu_get_cell_height(OptionMenu *option_menu, uint16_t row, bool selected,
                                         void *context) {
  SettingsOptionMenuData *data = context;
  return option_menu_system_cell_height(option_menu, pbl_i18n_get(data->rows[row], option_menu),
                                        selected);
}

OptionMenu *settings_option_menu_create(const char *i18n_title_key,
                                        OptionMenuContentType content_type, int choice,
                                        const OptionMenuCallbacks *callbacks_ref, uint16_t num_rows,
                                        bool icons_enabled, const char **rows, void *context) {
  OptionMenu *option_menu = option_menu_create();
  if (!option_menu) {
    return nullptr;
  }
  GColor highlight_bg = shell_prefs_get_theme_highlight_color();
  const OptionMenuConfig config = {
    .title = pbl_i18n_get(i18n_title_key, option_menu),
    .content_type = content_type,
    .choice = choice,
    .status_colors = {GColorWhite, GColorBlack},
    .highlight_colors = {highlight_bg, gcolor_legible_over(highlight_bg)},
    .icons_enabled = icons_enabled,
  };
  option_menu_configure(option_menu, &config);
  option_menu_set_colors_follow_theme(option_menu);
  SettingsOptionMenuData *data = app_malloc_check(sizeof(SettingsOptionMenuData));
  OptionMenuCallbacks callbacks = *callbacks_ref;
  *data = (SettingsOptionMenuData){
    .callbacks = callbacks,
    .context = context,
    .num_rows = num_rows,
    .rows = rows,
  };
  if (!callbacks.draw_row) {
    callbacks.draw_row = prv_menu_draw_row;
  }
  if (!callbacks.get_cell_height) {
    callbacks.get_cell_height = prv_menu_get_cell_height;
  }
  callbacks.get_num_rows = prv_menu_get_num_rows;
  callbacks.unload = prv_menu_unload;
  option_menu_set_callbacks(option_menu, &callbacks, data);
  return option_menu;
}

OptionMenu *settings_option_menu_push(const char *i18n_title_key,
                                      OptionMenuContentType content_type, int choice,
                                      const OptionMenuCallbacks *callbacks_ref, uint16_t num_rows,
                                      bool icons_enabled, const char **rows, void *context) {
  OptionMenu *const option_menu = settings_option_menu_create(
      i18n_title_key, content_type, choice, callbacks_ref, num_rows, icons_enabled, rows, context);
  if (option_menu) {
    const bool animated = true;
    app_window_stack_push(&option_menu->window, animated);
  }
  return option_menu;
}

void *settings_option_menu_get_context(SettingsOptionMenuData *data) {
  return data->context;
}
