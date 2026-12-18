/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <applib/ui/option_menu_window.h>

typedef struct {
  OptionMenuCallbacks callbacks;
  void *context;
  const char **rows;
  uint16_t num_rows;
} SettingsOptionMenuData;

OptionMenu *settings_option_menu_create(const char *i18n_title_key,
                                        OptionMenuContentType content_type, int choice,
                                        const OptionMenuCallbacks *callbacks, uint16_t num_rows,
                                        bool icons_enabled, const char **rows, void *context);

OptionMenu *settings_option_menu_push(const char *i18n_title_key,
                                      OptionMenuContentType content_type, int choice,
                                      const OptionMenuCallbacks *callbacks, uint16_t num_rows,
                                      bool icons_enabled, const char **rows, void *context);

void *settings_option_menu_get_context(SettingsOptionMenuData *data);

#ifdef CONFIG_PLATFORM_XTEINKX4PRO
uint16_t settings_text_size_height(OptionMenu *menu, uint16_t row, bool selected, void *context);
void settings_draw_text_size(OptionMenu *menu, GContext *ctx, const Layer *cell, const GRect *frame,
                             uint32_t row, bool selected, void *context);
#endif
