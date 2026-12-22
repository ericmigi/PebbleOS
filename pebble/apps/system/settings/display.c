/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "display.h"

#include "menu.h"
#include "notifications_private.h"
#include "option_menu.h"
#include "window.h"

#include <stdio.h>
#include <string.h>

#include <pbl/drivers/als.h>
#include <pbl/drivers/backlight.h>
#if defined(CONFIG_READER_GREY) && defined(CONFIG_DISPLAY_SSD1677)
#include <pbl/drivers/display/ssd1677.h>
#elif defined(CONFIG_DISPLAY_T5)
#include <pbl/drivers/display/t5.h>
#endif
#include <pbl/i18n/i18n.h>
#include <pbl/kernel/fatal.h>
#include <pbl/services/language_pack.h>
#include <pbl/services/light.h>
#include <pbl/util/size.h>

#include <applib/app_malloc.h>
#include <applib/ui/ui.h>
#include <process_state/app_state/app_state.h>
#include <resource/language_pack.h>
#include <shell/prefs.h>
#include <shell/system_theme.h>

// Forward decl so the parent menu can push the Backlight submenu.
static void prv_backlight_submenu_push(void);

typedef struct SettingsDisplayData {
  SettingsCallbacks callbacks;
  struct pbl_i18n_catalog_info packs[LANGUAGE_PACK_COUNT];
  uint8_t pack_slots[LANGUAGE_PACK_COUNT];
  uint8_t pack_count;
#ifdef CONFIG_PLATFORM_XTEINKX4PRO
  char brightness[5];
  bool edit_night;
#endif
  const char *language_labels[LANGUAGE_PACK_COUNT + 1];
} SettingsDisplayData;

typedef struct SettingsBacklightData {
  SettingsCallbacks callbacks;
  char als_value_buffer[16];         // Buffer for ALS value display
  char backlight_percent_buffer[16]; // Buffer for backlight percentage display
  AppTimer *update_timer;            // Timer for live updating debug values
  bool als_primed;                   // Whether we currently hold a pbl_als_prime() ref
} SettingsBacklightData;

static void prv_language_menu_select(OptionMenu *option_menu, int selection, void *context) {
  SettingsDisplayData *data = settings_option_menu_get_context((SettingsOptionMenuData *)context);
  if (selection > 0) {
    const uint8_t slot = data->pack_slots[selection - 1];
    struct pbl_i18n_catalog_info current;
    const struct pbl_i18n_catalog_info *previous = &data->packs[slot];
    if (!language_pack_get_info(slot, &current) || current.version != previous->version ||
        strcmp(current.locale, previous->locale) != 0) {
      app_window_stack_remove(&option_menu->window, true /* animated */);
      return;
    }
  }
  const ShellLanguage language =
      selection == 0 ? ShellLanguageEnglish
                     : shell_language_for_pack_slot(data->pack_slots[selection - 1]);
  app_window_stack_remove(&option_menu->window, true /* animated */);
  shell_prefs_set_language(language);
}

static void prv_language_menu_push(SettingsDisplayData *data) {
  data->pack_count = 0;
  data->language_labels[0] = "English";
  int selected = 0;
  for (uint8_t slot = 0; slot < LANGUAGE_PACK_COUNT; ++slot) {
    struct pbl_i18n_catalog_info *pack = &data->packs[slot];
    const bool valid = language_pack_get_info(slot, pack);
    if (!valid) {
      continue;
    }
    data->pack_slots[data->pack_count] = slot;
    data->language_labels[++data->pack_count] = pack->name;
    if (!shell_prefs_get_language_english() &&
        shell_prefs_get_language() == shell_language_for_pack_slot(slot)) {
      selected = data->pack_count;
    }
  }
  const uint8_t count = data->pack_count + 1;
  const OptionMenuCallbacks callbacks = {
    .select = prv_language_menu_select,
  };
  settings_option_menu_push(pbl_i18n_noop("Language"), OptionMenuContentType_SingleLine, selected,
                            &callbacks, count, false /* icons_enabled */, data->language_labels,
                            data);
}

// Text Size
/////////////////////////////

static const char *s_text_size_names[] = {
#if defined(CONFIG_PLATFORM_XTEINKX4PRO) && defined(CONFIG_SMALLER_TEXT_BY_DEFAULT)
  [SettingsContentSize_Small] = pbl_i18n_noop("Standard"),
  [SettingsContentSize_Default] = pbl_i18n_noop("Large"),
  [SettingsContentSize_Large] = pbl_i18n_noop("Extra Large"),
#else
  [SettingsContentSize_Small] = pbl_i18n_noop("Smaller"),
  [SettingsContentSize_Default] = pbl_i18n_ctx_noop("TextSize", "Default"),
  [SettingsContentSize_Large] = pbl_i18n_noop("Larger"),
#endif
};

static void prv_text_size_menu_select(OptionMenu *option_menu, int selection, void *context) {
  system_theme_set_content_size(settings_content_size_to_preferred_size(selection));
  app_window_stack_remove(&option_menu->window, true /* animated */);
}

static void prv_text_size_menu_push(SettingsDisplayData *data) {
  const OptionMenuCallbacks callbacks = {
    .select = prv_text_size_menu_select,
#ifdef CONFIG_PLATFORM_XTEINKX4PRO
    .draw_row = settings_draw_text_size,
    .get_cell_height = settings_text_size_height,
#endif
  };
  /// The option in the Settings app for choosing the text size of the system UI.
  const char *title = pbl_i18n_noop("Text Size");
  const SettingsContentSize index =
      settings_content_size_from_preferred_size(system_theme_get_content_size());
  settings_option_menu_push(title, OptionMenuContentType_SingleLine, index, &callbacks,
                            SettingsContentSizeCount, true /* icons_enabled */, s_text_size_names,
                            data);
}

// Intensity Settings
/////////////////////////////

#ifdef CONFIG_PLATFORM_XTEINKX4PRO
static const uint32_t s_intensity_values[] = {1, 5, 10, 15, 25, 35, 50, 75, 90, 100};
static const char *s_intensity_labels[] = {"1%",  "5%",  "10%", "15%", "25%",
                                           "35%", "50%", "75%", "90%", "100%"};
#define BACKLIGHT_SCALE_GRANULARITY 1
#else
static const uint32_t s_intensity_values[] = {10, 25, 50, 100};

static const char *s_intensity_labels[] = {
  pbl_i18n_noop("Low"), pbl_i18n_noop("Medium"), pbl_i18n_noop("High"), pbl_i18n_noop("Blinding")
};

#define BACKLIGHT_SCALE_GRANULARITY 5
#endif
// Normalize the result from light get brightness as it sometimes
// will round down/up by a %
static uint8_t prv_get_scaled_brightness(void) {
  return BACKLIGHT_SCALE_GRANULARITY *
         ((backlight_get_intensity() + BACKLIGHT_SCALE_GRANULARITY - 1) /
          BACKLIGHT_SCALE_GRANULARITY);
}

static int prv_intensity_get_selection_index() {
  const uint8_t intensity = prv_get_scaled_brightness();
#ifdef CONFIG_PLATFORM_XTEINKX4PRO
  // A phone can set a level between the reader's presets.
  int index = 0;
  while (index + 1 < (int)PBL_ARRAY_SIZE(s_intensity_values) &&
         2U * intensity > s_intensity_values[index] + s_intensity_values[index + 1]) {
    index++;
  }
  return index;
#else
  for (int i = 0; i < (int)PBL_ARRAY_SIZE(s_intensity_values); i++) {
    if (s_intensity_values[i] == intensity) {
      return i;
    }
  }
  return 0;
#endif
}

static void prv_intensity_menu_select(OptionMenu *option_menu, int selection, void *context) {
  backlight_set_intensity(s_intensity_values[selection]);
#ifdef CONFIG_PLATFORM_XTEINKX4PRO
  if (!backlight_is_enabled()) {
    light_toggle_enabled();
  } else {
    light_apply_frontlight_settings();
  }
  settings_menu_mark_dirty(SettingsMenuItemDisplay);
#endif
  app_window_stack_remove(&option_menu->window, true /*animated*/);
}

static void prv_intensity_menu_push(void *data) {
  const int index = prv_intensity_get_selection_index();
  const OptionMenuCallbacks callbacks = {
    .select = prv_intensity_menu_select,
  };
#ifdef CONFIG_PLATFORM_XTEINKX4PRO
  const char *title = pbl_i18n_noop("Brightness");
#else
  const char *title = PBL_IF_RECT_ELSE(pbl_i18n_noop("INTENSITY"), pbl_i18n_noop("Intensity"));
#endif
  settings_option_menu_push(title, OptionMenuContentType_SingleLine, index, &callbacks,
                            PBL_ARRAY_SIZE(s_intensity_labels), true /* icons_enabled */,
                            s_intensity_labels, data);
}

#if defined(CONFIG_PLATFORM_XTEINKX4PRO) && defined(CONFIG_BACKLIGHT_HAS_COLOR)
static const char *s_warmth_labels[] = {
  pbl_i18n_noop("Cool"),          pbl_i18n_noop("Slightly cool"), pbl_i18n_noop("Balanced"),
  pbl_i18n_noop("Slightly warm"), pbl_i18n_noop("Warm"),
};

static const uint32_t s_warmth_colors[] = {
  BACKLIGHT_COLOR_WHITE, 0xFFEFE8, 0xFFDFD1, 0xFFCFB9, BACKLIGHT_COLOR_WARM_WHITE,
};
static_assert(PBL_ARRAY_SIZE(s_warmth_colors) == PBL_ARRAY_SIZE(s_warmth_labels));

static int prv_warmth_index(bool night) {
  // Both reader drivers mix the two emitters using the blue component.
  const uint8_t blue = night ? backlight_get_night_color() : backlight_get_default_color();
  const unsigned span = 255 - (BACKLIGHT_COLOR_WARM_WHITE & 255);
  const unsigned last = PBL_ARRAY_SIZE(s_warmth_colors) - 1;
  return PBL_MIN(last, ((255 - blue) * last + span / 2) / span);
}

static void prv_warmth_select(OptionMenu *option_menu, int selection, void *context) {
  SettingsDisplayData *data = settings_option_menu_get_context(context);
  if (data->edit_night) {
    backlight_set_night_color(s_warmth_colors[selection]);
  } else {
    backlight_set_default_color(s_warmth_colors[selection]);
  }
  if (!backlight_is_enabled()) {
    light_toggle_enabled();
  }
  settings_menu_mark_dirty(SettingsMenuItemDisplay);
  app_window_stack_remove(&option_menu->window, true);
}

static const char *prv_warmth_title(bool night) {
  return night ? pbl_i18n_noop("Night warmth") : pbl_i18n_noop("Warmth");
}

static void prv_warmth_menu_push(SettingsDisplayData *data) {
  // Keep the selected profile stable if sunset occurs while the picker is open.
  data->edit_night = light_uses_night_color();
  const OptionMenuCallbacks callbacks = {.select = prv_warmth_select};
  settings_option_menu_push(prv_warmth_title(data->edit_night), OptionMenuContentType_SingleLine,
                            prv_warmth_index(data->edit_night), &callbacks,
                            PBL_ARRAY_SIZE(s_warmth_labels), true, s_warmth_labels, data);
}
#endif

#ifdef CONFIG_ORIENTATION_MANAGER
// Orientation Settings
/////////////////////////////
static const char *s_display_orientation_labels[] = {
  pbl_i18n_ctx_noop("Orientation", "Default"),
  pbl_i18n_noop("Left-Handed"),
};

static int prv_display_orientation_get_selection_index() {
  return display_orientation_is_left() ? 1 : 0;
}

static void prv_display_orientation_menu_select(OptionMenu *option_menu, int selection,
                                                void *context) {
  if (prv_display_orientation_get_selection_index() == selection) {
    // No change
    app_window_stack_remove(&option_menu->window, true /* animated */);
    return;
  }

  display_orientation_set_left(!display_orientation_is_left());
  app_window_stack_remove(&option_menu->window, true /* animated */);
}

static void prv_display_orientation_menu_push(SettingsDisplayData *data) {
  const int index = prv_display_orientation_get_selection_index();
  const OptionMenuCallbacks callbacks = {
    .select = prv_display_orientation_menu_select,
  };

  const char *title = pbl_i18n_noop("Orientation");
  settings_option_menu_push(title, OptionMenuContentType_SingleLine, index, &callbacks,
                            PBL_ARRAY_SIZE(s_display_orientation_labels), true,
                            s_display_orientation_labels, data);
}
#endif

// Timeout Settings
/////////////////////////////

static const uint32_t s_timeout_values[] = {3000, 5000, 8000};

static const char *s_timeout_labels[] = {
  pbl_i18n_noop("3 Seconds"), pbl_i18n_noop("5 Seconds"), pbl_i18n_noop("8 Seconds")
};

static int prv_timeout_get_selection_index() {
  uint32_t timeout_ms = backlight_get_timeout_ms();
  for (size_t i = 0; i < PBL_ARRAY_SIZE(s_timeout_values); i++) {
    if (s_timeout_values[i] == timeout_ms) {
      return i;
    }
  }
  return 0;
}

static void prv_timeout_menu_select(OptionMenu *option_menu, int selection, void *context) {
  backlight_set_timeout_ms(s_timeout_values[selection]);
  app_window_stack_remove(&option_menu->window, true /* animated */);
}

static void prv_timeout_menu_push(SettingsBacklightData *data) {
  int index = prv_timeout_get_selection_index();
  const OptionMenuCallbacks callbacks = {
    .select = prv_timeout_menu_select,
  };
  const char *title = PBL_IF_RECT_ELSE(pbl_i18n_noop("TIMEOUT"), pbl_i18n_noop("Timeout"));
  settings_option_menu_push(title, OptionMenuContentType_SingleLine, index, &callbacks,
                            PBL_ARRAY_SIZE(s_timeout_labels), true /* icons_enabled */,
                            s_timeout_labels, data);
}

// Touch Wake Settings
/////////////////////////////
#ifdef CONFIG_TOUCH
static const char *s_touch_wake_labels[] = {
  [BacklightTouchWake_DoubleTap] = pbl_i18n_noop("Double Tap"),
  [BacklightTouchWake_Tap] = pbl_i18n_noop("Tap"),
  [BacklightTouchWake_Off] = pbl_i18n_ctx_noop("TouchWake", "Off"),
};

static void prv_touch_wake_menu_select(OptionMenu *option_menu, int selection, void *context) {
  backlight_set_touch_wake((BacklightTouchWake)selection);
  app_window_stack_remove(&option_menu->window, true /* animated */);
}

static void prv_touch_wake_menu_push(SettingsBacklightData *data) {
  const int index = (int)backlight_get_touch_wake();
  const OptionMenuCallbacks callbacks = {
    .select = prv_touch_wake_menu_select,
  };
  const char *title =
      PBL_IF_RECT_ELSE(pbl_i18n_noop("WAKE ON TOUCH"), pbl_i18n_noop("Wake on touch"));
  settings_option_menu_push(title, OptionMenuContentType_SingleLine, index, &callbacks,
                            PBL_ARRAY_SIZE(s_touch_wake_labels), true /* icons_enabled */,
                            s_touch_wake_labels, data);
}
#endif

// Dynamic Backlight Settings
/////////////////////////////
#ifdef CONFIG_DYNAMIC_BACKLIGHT
static const char *s_dynamic_mode_labels[BacklightDynamicModeCount] = {
  [BacklightDynamicMode_Off] = pbl_i18n_ctx_noop("DynBacklight", "Off"),
  [BacklightDynamicMode_Bright] = pbl_i18n_noop("Bright"),
  [BacklightDynamicMode_Standard] = pbl_i18n_noop("Standard"),
  [BacklightDynamicMode_Dim] = pbl_i18n_noop("Dim"),
};

static void prv_dynamic_mode_menu_select(OptionMenu *option_menu, int selection, void *context) {
  light_set_dynamic_mode((BacklightDynamicMode)selection);
  app_window_stack_remove(&option_menu->window, true /* animated */);
}

static void prv_dynamic_mode_menu_push(SettingsBacklightData *data) {
  const int index = (int)backlight_get_dynamic_mode();
  const OptionMenuCallbacks callbacks = {
    .select = prv_dynamic_mode_menu_select,
  };
  const char *title =
      PBL_IF_RECT_ELSE(pbl_i18n_noop("DYNAMIC BACKLIGHT"), pbl_i18n_noop("Dynamic Backlight"));
  settings_option_menu_push(title, OptionMenuContentType_SingleLine, index, &callbacks,
                            PBL_ARRAY_SIZE(s_dynamic_mode_labels), true /* icons_enabled */,
                            s_dynamic_mode_labels, data);
}
#endif

// Backlight Preset Settings
/////////////////////////////
static const char *s_backlight_preset_labels[BacklightPresetCount] = {
  [BacklightPreset_MaxBrightness] = pbl_i18n_noop("Max Brightness"),
  [BacklightPreset_Standard] = pbl_i18n_noop("Standard"),
  [BacklightPreset_BatterySaver] = pbl_i18n_noop("Battery Saver"),
  [BacklightPreset_Advanced] = pbl_i18n_noop("Advanced"),
};

static void prv_preset_menu_select(OptionMenu *option_menu, int selection, void *context) {
  backlight_set_preset((BacklightPreset)selection);
  if (selection != BacklightPreset_Advanced) {
    // Briefly turn the light on so the user sees the new preset's brightness.
    light_enable_interaction();
  }
  // Selecting (or leaving) Advanced adds/removes the Backlight Settings row.
  settings_menu_reload_data(SettingsMenuItemDisplay);
  settings_menu_mark_dirty(SettingsMenuItemDisplay);
  app_window_stack_remove(&option_menu->window, true /* animated */);
}

static void prv_preset_menu_push(SettingsDisplayData *data) {
  const int index = (int)backlight_get_preset();
  const OptionMenuCallbacks callbacks = {
    .select = prv_preset_menu_select,
  };
  const char *title = PBL_IF_RECT_ELSE(pbl_i18n_noop("BACKLIGHT"), pbl_i18n_noop("Backlight"));
  settings_option_menu_push(title, OptionMenuContentType_SingleLine, index, &callbacks,
                            PBL_ARRAY_SIZE(s_backlight_preset_labels), true /* icons_enabled */,
                            s_backlight_preset_labels, data);
}

// Legacy App Mode Settings (Obelix only)
/////////////////////////////
#ifdef CONFIG_APP_SCALING
static const char *s_legacy_app_mode_labels[] = {
  pbl_i18n_noop("Centered"), pbl_i18n_noop("Scaled (Nearest)"), pbl_i18n_noop("Scaled (Bilinear)")
};

static void prv_legacy_app_mode_menu_select(OptionMenu *option_menu, int selection, void *context) {
  shell_prefs_set_legacy_app_render_mode((LegacyAppRenderMode)selection);
  app_window_stack_remove(&option_menu->window, true /*animated*/);
}

static void prv_legacy_app_mode_menu_push(SettingsDisplayData *data) {
  const int index = (int)shell_prefs_get_legacy_app_render_mode();
  const OptionMenuCallbacks callbacks = {
    .select = prv_legacy_app_mode_menu_select,
  };
  const char *title = pbl_i18n_noop("Legacy App Display");
  settings_option_menu_push(title, OptionMenuContentType_SingleLine, index, &callbacks,
                            PBL_ARRAY_SIZE(s_legacy_app_mode_labels), false /* icons_enabled */,
                            s_legacy_app_mode_labels, data);
}
#endif

// Backlight submenu
//////////////////////////////////////////////////////////////////////////////

enum SettingsBacklightItem {
  SettingsBacklightMode,
  SettingsBacklightAmbientSensor,
#ifdef CONFIG_DYNAMIC_BACKLIGHT
  SettingsBacklightDynamicIntensity,
#endif
  SettingsBacklightIntensity,
  SettingsBacklightMotionWake,
#ifdef CONFIG_TOUCH
  SettingsBacklightTouchWake,
#endif
  SettingsBacklightTimeout,
  NumSettingsBacklightItems
};

static bool prv_backlight_item_is_visible(uint16_t item) {
  switch (item) {
    case SettingsBacklightMode:
    case SettingsBacklightTimeout:
      // Always shown, even when the backlight is off.
      return true;
#ifdef CONFIG_TOUCH
    // The wake-on-touch row is only relevant when global touch is enabled.
    // It gets hidden dynamically (not just gated at compile time) so users
    // don't see a dangling backlight option that can't do anything.
    case SettingsBacklightTouchWake:
      return backlight_is_enabled() && touch_is_globally_enabled();
#endif
    default:
      return backlight_is_enabled();
  }
}

static uint16_t prv_backlight_item_from_row(uint16_t row) {
  uint16_t visible_row = 0;
  for (uint16_t item = 0; item < NumSettingsBacklightItems; item++) {
    if (!prv_backlight_item_is_visible(item)) {
      continue;
    }
    if (visible_row == row) {
      return item;
    }
    visible_row++;
  }
  pbl_panic();
}

static void prv_backlight_select_click_cb(SettingsCallbacks *context, uint16_t row) {
  SettingsBacklightData *data = (SettingsBacklightData *)context;
  switch (prv_backlight_item_from_row(row)) {
    case SettingsBacklightMode:
      light_toggle_enabled();
      break;
    case SettingsBacklightMotionWake:
      backlight_set_motion_enabled(!backlight_is_motion_enabled());
      break;
#ifdef CONFIG_TOUCH
    case SettingsBacklightTouchWake:
      prv_touch_wake_menu_push(data);
      break;
#endif
    case SettingsBacklightAmbientSensor:
      light_toggle_ambient_sensor_enabled();
      break;
#ifdef CONFIG_DYNAMIC_BACKLIGHT
    case SettingsBacklightDynamicIntensity:
      prv_dynamic_mode_menu_push(data);
      break;
#endif
    case SettingsBacklightIntensity:
      prv_intensity_menu_push(data);
      break;
    case SettingsBacklightTimeout:
      prv_timeout_menu_push(data);
      break;
    default:
      pbl_panic();
  }
  settings_menu_reload_data(SettingsMenuItemDisplay);
  settings_menu_mark_dirty(SettingsMenuItemDisplay);
}

static void prv_backlight_draw_row_cb(SettingsCallbacks *context, GContext *ctx,
                                      const Layer *cell_layer, uint16_t row, bool selected) {
  SettingsBacklightData *data = (SettingsBacklightData *)context;
  const char *title = nullptr;
  const char *subtitle = nullptr;
  switch (prv_backlight_item_from_row(row)) {
    case SettingsBacklightMode:
      title = pbl_i18n_noop("Backlight");
      if (backlight_is_enabled()) {
#ifdef CONFIG_DYNAMIC_BACKLIGHT
        if (backlight_is_dynamic_intensity_enabled()) {
          uint8_t current_percent = light_get_current_brightness_percent();
          snprintf(data->backlight_percent_buffer, sizeof(data->backlight_percent_buffer),
                   pbl_i18n_get("On - %d%%", data), (int)current_percent);
          subtitle = data->backlight_percent_buffer;
        } else {
          subtitle = pbl_i18n_ctx_noop("DeviceState", "On");
        }
#else
        subtitle = pbl_i18n_ctx_noop("DeviceState", "On");
#endif
      } else {
        subtitle = pbl_i18n_ctx_noop("DeviceState", "Off");
      }
      break;
    case SettingsBacklightMotionWake:
      title = pbl_i18n_noop("Wake on motion");
      subtitle = backlight_is_motion_enabled() ? pbl_i18n_noop("On") : pbl_i18n_noop("Off");
      break;
#ifdef CONFIG_TOUCH
    case SettingsBacklightTouchWake:
      title = pbl_i18n_noop("Wake on touch");
      subtitle = s_touch_wake_labels[backlight_get_touch_wake()];
      break;
#endif
    case SettingsBacklightAmbientSensor:
      title = pbl_i18n_noop("Ambient Sensor");
      if (backlight_is_ambient_sensor_enabled()) {
        uint32_t als_value = light_get_ambient_gate_lux();
        snprintf(data->als_value_buffer, sizeof(data->als_value_buffer),
                 pbl_i18n_get("On (%d)", data), (int)als_value);
        subtitle = data->als_value_buffer;
      } else {
        subtitle = pbl_i18n_ctx_noop("DeviceState", "Off");
      }
      break;
#ifdef CONFIG_DYNAMIC_BACKLIGHT
    case SettingsBacklightDynamicIntensity:
      title = pbl_i18n_noop("Dynamic Backlight");
      subtitle = s_dynamic_mode_labels[backlight_get_dynamic_mode()];
      break;
#endif
    case SettingsBacklightIntensity:
#ifdef CONFIG_DYNAMIC_BACKLIGHT
      title = backlight_is_dynamic_intensity_enabled() ? pbl_i18n_noop("Max Intensity")
                                                       : pbl_i18n_noop("Intensity");
#else
      title = pbl_i18n_noop("Intensity");
#endif
      subtitle = s_intensity_labels[prv_intensity_get_selection_index()];
      break;
    case SettingsBacklightTimeout:
      title = pbl_i18n_noop("Timeout");
      subtitle = s_timeout_labels[prv_timeout_get_selection_index()];
      break;
    default:
      pbl_panic();
  }
  settings_draw_preference(ctx, cell_layer, pbl_i18n_get(title, data),
                           pbl_i18n_get(subtitle, data));
}

static uint16_t prv_backlight_num_rows_cb(SettingsCallbacks *context) {
  uint16_t rows = 0;
  for (uint16_t item = 0; item < NumSettingsBacklightItems; item++) {
    if (prv_backlight_item_is_visible(item)) {
      rows++;
    }
  }
  return rows;
}

// Timer refresh while the Backlight submenu is visible — lets us live-update
// the ALS reading and the dynamic-backlight percentage subtitle.
#define UPDATE_INTERVAL_MS 500
static void prv_backlight_update_timer_cb(void *context) {
  SettingsBacklightData *data = (SettingsBacklightData *)context;
  settings_menu_mark_dirty(SettingsMenuItemDisplay);
  data->update_timer = app_timer_register(UPDATE_INTERVAL_MS, prv_backlight_update_timer_cb, data);
}

static void prv_backlight_appear_cb(SettingsCallbacks *context) {
  SettingsBacklightData *data = (SettingsBacklightData *)context;
  if (!data->update_timer) {
    data->update_timer =
        app_timer_register(UPDATE_INTERVAL_MS, prv_backlight_update_timer_cb, data);
  }
  // Hold the ALS in continuous mode while this submenu is visible so the
  // 500 ms refresh tick doesn't pay a full integration time per read.
  if (!data->als_primed) {
    pbl_als_prime(ALS);
    data->als_primed = true;
  }
}

static void prv_backlight_hide_cb(SettingsCallbacks *context) {
  SettingsBacklightData *data = (SettingsBacklightData *)context;
  if (data->update_timer) {
    app_timer_cancel(data->update_timer);
    data->update_timer = nullptr;
  }
  if (data->als_primed) {
    pbl_als_release(ALS);
    data->als_primed = false;
  }
}

static void prv_backlight_deinit_cb(SettingsCallbacks *context) {
  SettingsBacklightData *data = (SettingsBacklightData *)context;
  if (data->update_timer) {
    app_timer_cancel(data->update_timer);
    data->update_timer = nullptr;
  }
  if (data->als_primed) {
    pbl_als_release(ALS);
    data->als_primed = false;
  }
  pbl_i18n_free_all(data);
  app_free(data);
}

static void prv_backlight_submenu_push(void) {
  SettingsBacklightData *data = app_malloc_check(sizeof(*data));
  *data = (SettingsBacklightData){};

  data->callbacks = (SettingsCallbacks){
    .deinit = prv_backlight_deinit_cb,
    .draw_row = prv_backlight_draw_row_cb,
    .select_click = prv_backlight_select_click_cb,
    .num_rows = prv_backlight_num_rows_cb,
    .appear = prv_backlight_appear_cb,
    .hide = prv_backlight_hide_cb,
  };

  const char *title = pbl_i18n_noop("Backlight Settings");
  Window *window =
      settings_window_create_with_title(SettingsMenuItemDisplay, title, &data->callbacks);
  app_window_stack_push(window, true /* animated */);
}

// Display top-level menu
//////////////////////////////////////////////////////////////////////////////

enum SettingsDisplayItem {
#ifdef CONFIG_PLATFORM_XTEINKX4PRO
  SettingsDisplayFrontlight,
  SettingsDisplayBrightness,
#ifdef CONFIG_BACKLIGHT_HAS_COLOR
  SettingsDisplayWarmth,
#endif
#endif
#if defined(CONFIG_READER_GREY) && defined(CONFIG_DISPLAY_SSD1677)
  SettingsDisplayRefresh,
#elif defined(CONFIG_DISPLAY_T5)
  SettingsDisplayRefresh,
  SettingsDisplayGrey,
#endif
  SettingsDisplayBacklight,
  SettingsDisplayBacklightSettings,
#ifdef CONFIG_TOUCH
  SettingsDisplayTouchNav,
  SettingsDisplayTouchNavMenus,
#endif
#ifdef CONFIG_ORIENTATION_MANAGER
  SettingsDisplayOrientation,
#endif
  SettingsDisplayTextSize,
  SettingsDisplayLanguage,
#ifdef CONFIG_APP_SCALING
  SettingsDisplayLegacyAppMode,
#endif
  NumSettingsDisplayItems
};

static bool prv_display_item_is_visible(uint16_t item) {
#ifdef CONFIG_PLATFORM_XTEINKX4PRO
  if (item == SettingsDisplayBacklight || item == SettingsDisplayBacklightSettings) {
    return false;
  }
#endif
  // The full backlight submenu only shows for the Advanced backlight mode;
  // the presets cover everything it contains.
  if (item == SettingsDisplayBacklightSettings) {
    return backlight_get_preset() == BacklightPreset_Advanced;
  }
#ifdef CONFIG_TOUCH
  // The Touch Navigation row (native menu gestures) only has an effect while the master Touch
  // switch is on.
  if (item == SettingsDisplayTouchNavMenus) {
    return touch_is_globally_enabled();
  }
#endif
  return true;
}

static uint16_t prv_display_item_from_row(uint16_t row) {
  uint16_t visible_row = 0;
  for (uint16_t item = 0; item < NumSettingsDisplayItems; item++) {
    if (!prv_display_item_is_visible(item)) {
      continue;
    }
    if (visible_row == row) {
      return item;
    }
    visible_row++;
  }
  pbl_panic();
}

static void prv_display_select_click_cb(SettingsCallbacks *context, uint16_t row) {
  switch (prv_display_item_from_row(row)) {
#ifdef CONFIG_PLATFORM_XTEINKX4PRO
    case SettingsDisplayFrontlight:
      light_toggle_enabled();
      break;
    case SettingsDisplayBrightness:
      prv_intensity_menu_push(context);
      break;
#ifdef CONFIG_BACKLIGHT_HAS_COLOR
    case SettingsDisplayWarmth:
      prv_warmth_menu_push((SettingsDisplayData *)context);
      break;
#endif
#endif
#if defined(CONFIG_READER_GREY) && defined(CONFIG_DISPLAY_SSD1677)
    case SettingsDisplayRefresh:
      ssd1677_fast_request_clean();
      return;
#elif defined(CONFIG_DISPLAY_T5)
    case SettingsDisplayRefresh:
      t5_refresh();
      return;
    case SettingsDisplayGrey:
      t5_set_grey_mode((t5_grey_mode() + 1) % 3);
      break;
#endif
    case SettingsDisplayBacklight:
      prv_preset_menu_push((SettingsDisplayData *)context);
      break;
    case SettingsDisplayBacklightSettings:
      prv_backlight_submenu_push();
      break;
#ifdef CONFIG_TOUCH
    case SettingsDisplayTouchNav:
      // The master "Touch" row IS the global touch kill switch:
      // off = sensor down, events dropped, nothing touch-driven anywhere.
      touch_set_globally_enabled(!touch_is_globally_enabled());
      break;
    case SettingsDisplayTouchNavMenus:
      touch_set_navigation_menu_enabled(!touch_navigation_menu_is_enabled());
      break;
#endif
#ifdef CONFIG_ORIENTATION_MANAGER
    case SettingsDisplayOrientation:
      prv_display_orientation_menu_push((SettingsDisplayData *)context);
      break;
#endif
    case SettingsDisplayTextSize:
      prv_text_size_menu_push((SettingsDisplayData *)context);
      break;
    case SettingsDisplayLanguage:
      prv_language_menu_push((SettingsDisplayData *)context);
      break;
#ifdef CONFIG_APP_SCALING
    case SettingsDisplayLegacyAppMode:
      prv_legacy_app_mode_menu_push((SettingsDisplayData *)context);
      break;
#endif
    default:
      pbl_panic();
  }
  settings_menu_reload_data(SettingsMenuItemDisplay);
  settings_menu_mark_dirty(SettingsMenuItemDisplay);
}

static void prv_display_draw_row_cb(SettingsCallbacks *context, GContext *ctx,
                                    const Layer *cell_layer, uint16_t row, bool selected) {
  SettingsDisplayData *data = (SettingsDisplayData *)context;
  const char *title = nullptr;
  const char *subtitle = nullptr;
  const uint16_t item = prv_display_item_from_row(row);
  switch (item) {
#ifdef CONFIG_PLATFORM_XTEINKX4PRO
    case SettingsDisplayFrontlight:
      title = pbl_i18n_noop("Frontlight");
      subtitle = backlight_is_enabled() ? pbl_i18n_noop("On") : pbl_i18n_noop("Off");
      break;
    case SettingsDisplayBrightness:
      title = pbl_i18n_noop("Brightness");
      snprintf(data->brightness, sizeof(data->brightness), "%u%%",
               (unsigned)backlight_get_intensity());
      subtitle = data->brightness;
      break;
#ifdef CONFIG_BACKLIGHT_HAS_COLOR
    case SettingsDisplayWarmth: {
      const bool night = light_uses_night_color();
      title = prv_warmth_title(night);
      subtitle = s_warmth_labels[prv_warmth_index(night)];
      break;
    }
#endif
#endif
#ifdef CONFIG_DISPLAY_T5
    case SettingsDisplayGrey:
      title = pbl_i18n_noop("Grayscale");
      switch (t5_grey_mode()) {
        case T5_AUTO:
          subtitle = pbl_i18n_noop("Auto · 16 tones");
          break;
        case T5_FAST:
          subtitle = pbl_i18n_noop("Fast · 4 tones");
          break;
        case T5_MONO:
          subtitle = pbl_i18n_noop("Black and white");
          break;
      }
      break;
#endif
#if (defined(CONFIG_READER_GREY) && defined(CONFIG_DISPLAY_SSD1677)) || defined(CONFIG_DISPLAY_T5)
    case SettingsDisplayRefresh:
      title = pbl_i18n_noop("Refresh Screen");
      subtitle = pbl_i18n_noop("Clear ghosting");
      break;
#endif
    case SettingsDisplayBacklight:
      title = pbl_i18n_noop("Backlight");
      subtitle = backlight_is_enabled() ? s_backlight_preset_labels[backlight_get_preset()]
                                        : pbl_i18n_ctx_noop("DeviceState", "Off");
      break;
    case SettingsDisplayBacklightSettings:
      title = pbl_i18n_noop("Backlight Settings");
      break;
#ifdef CONFIG_TOUCH
    case SettingsDisplayTouchNav:
      title = pbl_i18n_noop("Touch");
      subtitle = touch_is_globally_enabled() ? pbl_i18n_noop("On") : pbl_i18n_noop("Off");
      break;
    case SettingsDisplayTouchNavMenus:
      title = pbl_i18n_noop("Touch Navigation");
      subtitle = touch_navigation_menu_is_enabled() ? pbl_i18n_noop("On") : pbl_i18n_noop("Off");
      break;
#endif
#ifdef CONFIG_ORIENTATION_MANAGER
    case SettingsDisplayOrientation:
      title = pbl_i18n_noop("Orientation");
      subtitle = s_display_orientation_labels[prv_display_orientation_get_selection_index()];
      break;
#endif
    case SettingsDisplayTextSize: {
      /// String within Settings->Display that describes the text font size
      title = pbl_i18n_noop("Text Size");
      const SettingsContentSize index =
          settings_content_size_from_preferred_size(system_theme_get_content_size());
      subtitle = (index < SettingsContentSizeCount) ? s_text_size_names[index] : "";
      break;
    }
    case SettingsDisplayLanguage:
      title = pbl_i18n_noop("Language");
      subtitle = pbl_i18n_get_lang_name();
      break;
#ifdef CONFIG_APP_SCALING
    case SettingsDisplayLegacyAppMode:
      title = pbl_i18n_noop("Legacy Apps");
      subtitle = s_legacy_app_mode_labels[shell_prefs_get_legacy_app_render_mode()];
      break;
#endif
    default:
      pbl_panic();
  }
#ifdef CONFIG_READER_THREE_BUTTON
  if ((item == SettingsDisplayTouchNav && !touch_is_globally_enabled()) ||
      (item == SettingsDisplayTouchNavMenus && !touch_navigation_menu_is_enabled())) {
    subtitle = pbl_i18n_noop("Off · Hold Power 1s to select");
  }
#endif
  settings_draw_preference(ctx, cell_layer, pbl_i18n_get(title, data),
                           pbl_i18n_get(subtitle, data));
}

static uint16_t prv_display_num_rows_cb(SettingsCallbacks *context) {
  uint16_t rows = 0;
  for (uint16_t item = 0; item < NumSettingsDisplayItems; item++) {
    if (prv_display_item_is_visible(item)) {
      rows++;
    }
  }
  return rows;
}

static void prv_display_deinit_cb(SettingsCallbacks *context) {
  SettingsDisplayData *data = (SettingsDisplayData *)context;
  pbl_i18n_free_all(data);
  app_free(data);
}

static Window *prv_init(void) {
  SettingsDisplayData *data = app_malloc_check(sizeof(*data));
  *data = (SettingsDisplayData){};

  data->callbacks = (SettingsCallbacks){
    .deinit = prv_display_deinit_cb,
    .draw_row = prv_display_draw_row_cb,
    .select_click = prv_display_select_click_cb,
    .num_rows = prv_display_num_rows_cb,
  };

  return settings_window_create(SettingsMenuItemDisplay, &data->callbacks);
}

const SettingsModuleMetadata *settings_display_get_info(void) {
  static const SettingsModuleMetadata s_module_info = {
    .name = pbl_i18n_noop("Display"),
    .init = prv_init,
  };

  return &s_module_info;
}
