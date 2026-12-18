/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "menu_layer.h"

#include <pbl/util/math.h>

#include <applib/ui/kino/kino_reel.h>
#include <applib/ui/kino/kino_reel_gbitmap_private.h>
#include <applib/ui/menu_text_scroll.h>
#include <applib/ui/window.h>
#include <kernel/pebble_tasks.h>
#include <process_management/app_install_types.h>
#include <process_management/process_manager.h>
#include <shell/system_theme.h>
#include <shell/system_theme_style.h>
#include <syscall/syscall.h>

/////////////////////////////////
// System Provided Cell Types
//
// NOTES: Below are the implementations of system provided cell drawing functions.
//

//////////////////////
// Basic menu cell

//! Third-party apps keep the runtime platform's default size so their layouts are unaffected by
//! the user's preferred content size.
static bool prv_use_platform_default_size(void) {
  return (pebble_task_get_current() == PebbleTask_App) &&
         !app_install_id_from_system(sys_process_manager_get_current_process_id());
}

static const SystemThemeMenuCellStyle *prv_get_cell_style(void) {
#ifdef CONFIG_READER_GREY
  if (system_theme_uses_watch_layout()) {
    static const SystemThemeMenuCellStyle s_watch_style = {
      .basic_cell_height = 44,
      .app_basic_cell_height = 44,
      .small_cell_height = 34,
      .horizontal_inset = 5,
      .title_subtitle_left_margin = 30,
    };
    return &s_watch_style;
  }
#endif
  const PreferredContentSize size =
      prv_use_platform_default_size() ? system_theme_get_default_content_size_for_runtime_platform()
                                      : system_theme_get_content_size();
  return &system_theme_get_style_for_size(size)->menu_cell;
}

bool menu_text_scroll_is_allowed(void) {
  return !prv_use_platform_default_size();
}

int16_t menu_text_scroll_get_overflow(GContext *ctx, const char *text, GFont font,
                                      const GRect *box) {
  const int16_t max_width = 1000;
  const GSize size =
      graphics_text_layout_get_max_used_size(ctx, text, font, GRect(0, 0, max_width, box->size.h),
                                             GTextOverflowModeFill, GTextAlignmentLeft, nullptr);
  return PBL_MAX(0, size.w - box->size.w);
}

void menu_text_scroll_draw_text(GContext *ctx, const char *text, GFont font, const GRect *box,
                                GTextOverflowMode overflow_mode, int16_t overflow, int16_t offset) {
  if (overflow <= 0 || offset <= 0) {
    graphics_draw_text(ctx, text, font, *box, overflow_mode, GTextAlignmentLeft, nullptr);
    return;
  }

  const GRect saved_clip_box = ctx->draw_state.clip_box;
  GRect clip_box = grect_to_global_coordinates(*box, ctx);
  grect_clip(&clip_box, &saved_clip_box);
  ctx->draw_state.clip_box = clip_box;

  GRect text_box = *box;
  text_box.origin.x -= PBL_MIN(offset, overflow);
  text_box.size.w += overflow;
  graphics_draw_text(ctx, text, font, text_box, GTextOverflowModeFill, GTextAlignmentLeft, nullptr);

  ctx->draw_state.clip_box = saved_clip_box;
}

#if PBL_RECT
//! Draws non-scrolling text directly so legacy apps, whose stack is only 2 KiB, don't pay for the
//! scroll helper's frame on every menu cell.
static PBL_ALWAYS_INLINE void prv_draw_cell_text(GContext *ctx, const char *text, GFont font,
                                                 const GRect *box, GTextOverflowMode overflow_mode,
                                                 int16_t overflow, int16_t offset) {
  if (overflow <= 0 || offset <= 0) {
    graphics_draw_text(ctx, text, font, *box, overflow_mode, GTextAlignmentLeft, nullptr);
  } else {
    menu_text_scroll_draw_text(ctx, text, font, box, overflow_mode, overflow, offset);
  }
}
#endif

#ifdef CONFIG_PLATFORM_XTEINKX4PRO
void menu_cell_draw_reader_back(GContext *ctx, Layer *layer, GPoint origin, GColor color) {
  const GPoint center =
      GPoint(origin.x + READER_BACK_WIDTH / 2, origin.y + READER_MENU_HEADER_HEIGHT / 2);
  graphics_context_set_stroke_color(ctx, color);
  graphics_context_set_stroke_width(ctx, 6);
  graphics_draw_line(ctx, GPoint(center.x + 7, center.y - 15), GPoint(center.x - 8, center.y));
  graphics_draw_line(ctx, GPoint(center.x - 8, center.y), GPoint(center.x + 7, center.y + 15));
  graphics_context_set_stroke_width(ctx, 1);

  Window *window = layer ? layer_get_window(layer) : nullptr;
  RecognizerManager *manager = window ? window_get_recognizer_manager(window) : nullptr;
  if (manager && manager->window == window) {
    const GPoint offset = ctx->draw_state.drawing_box.origin;
    manager->reader_back = GRect(offset.x + origin.x, offset.y + origin.y, READER_BACK_WIDTH,
                                 READER_MENU_HEADER_HEIGHT);
  }
}

void menu_cell_draw_reader_header(GContext *ctx, Layer *layer, int16_t width, const char *title) {
#ifdef CONFIG_RECOVERY_FW
  const GFont font = system_theme_get_font(TextStyleFont_Header);
#else
  const GFont font = system_theme_get_font(TextStyleFont_Title);
#endif
  const int height = fonts_get_font_height(font);
  const int top = (READER_MENU_HEADER_HEIGHT - height) / 2 - fonts_get_font_cap_offset(font);
  const int left = layer ? READER_BACK_WIDTH : READER_MENU_INSET;
  if (layer) {
    menu_cell_draw_reader_back(ctx, layer, GPointZero, system_theme_get_fg_color());
  }
  graphics_context_set_text_color(ctx, system_theme_get_fg_color());
  graphics_draw_text(ctx, title, font,
                     GRect(left, top, width - left - READER_MENU_INSET, height + 4),
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, nullptr);
  graphics_context_set_fill_color(ctx, system_theme_get_fg_color());
  graphics_fill_rect(ctx, &GRect(0, READER_MENU_HEADER_HEIGHT - 3, width, 3));
}

void menu_cell_draw_reader_add(GContext *ctx, const Layer *cell_layer, const char *label,
                               bool enabled) {
  graphics_context_set_text_color(ctx, system_theme_get_fg_color());
  const int cy = cell_layer->bounds.size.h / 2;
  graphics_context_set_fill_color(ctx, enabled ? system_theme_get_fg_color() : GColorDarkGray);
  graphics_fill_rect(ctx, &GRect(40, cy - 3, 30, 6));
  graphics_fill_rect(ctx, &GRect(52, cy - 15, 6, 30));
  const GFont title = fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD);
  const int top = cy - fonts_get_font_height(title) / 2 - fonts_get_font_cap_offset(title);
  graphics_draw_text(ctx, label, title, GRect(92, top, cell_layer->bounds.size.w - 124, 64),
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, nullptr);
}

void menu_cell_draw_reader_selection(GContext *ctx, const Layer *cell_layer) {
  if (!menu_cell_layer_is_highlighted(cell_layer)) {
    return;
  }
  graphics_context_set_fill_color(ctx, system_theme_get_bg_color());
  graphics_fill_rect(ctx, &cell_layer->bounds);
  GRect selection = grect_inset(cell_layer->bounds, GEdgeInsets(4, READER_MENU_INSET));
  graphics_context_set_fill_color(ctx,
                                  system_theme_is_dark_mode() ? GColorDarkGray : GColorLightGray);
  // A narrow outline avoids leaving a full row of grey behind on the first swipe.
  const int x = selection.origin.x, y = selection.origin.y;
  const int w = selection.size.w, h = selection.size.h;
  graphics_fill_rect(ctx, &GRect(x, y, w, 2));
  graphics_fill_rect(ctx, &GRect(x, y + h - 2, w, 2));
  graphics_fill_rect(ctx, &GRect(x + w - 2, y, 2, h));
  // Keep the selection legible on the binary pass.
  graphics_context_set_fill_color(ctx, system_theme_get_fg_color());
  graphics_fill_rect(ctx, &GRect(x, y, 5, h));
  graphics_context_set_fill_color(ctx, system_theme_get_bg_color());
  graphics_context_set_text_color(ctx, system_theme_get_fg_color());
  ctx->draw_state.tint_color = system_theme_get_fg_color();
}
#endif

int16_t menu_cell_basic_cell_height(void) {
  const SystemThemeMenuCellStyle *style = prv_get_cell_style();
  return prv_use_platform_default_size() ? style->app_basic_cell_height : style->basic_cell_height;
}

int16_t menu_cell_small_cell_height(void) {
  return prv_get_cell_style()->small_cell_height;
}

int16_t menu_cell_small_cell_height_for_size(PreferredContentSize size) {
  return system_theme_get_style_for_size(size)->menu_cell.small_cell_height;
}

int16_t menu_cell_basic_horizontal_inset(void) {
  return prv_get_cell_style()->horizontal_inset;
}

int16_t menu_cell_basic_horizontal_inset_for_size(PreferredContentSize size) {
  return system_theme_get_style_for_size(size)->menu_cell.horizontal_inset;
}

#if PBL_RECT
static int16_t prv_title_subtitle_left_margin(void) {
  return prv_get_cell_style()->title_subtitle_left_margin;
}
#endif

static GFont prv_get_cell_font(TextStyleFont font) {
#ifdef CONFIG_READER_GREY
  if (system_theme_uses_watch_layout()) {
    return fonts_get_system_font(font == TextStyleFont_MenuCellTitle ? FONT_KEY_GOTHIC_24_BOLD
                                                                     : FONT_KEY_GOTHIC_18);
  }
#endif
  return prv_use_platform_default_size() ? system_theme_get_font_for_default_size(font)
                                         : system_theme_get_font(font);
}

static PBL_ALWAYS_INLINE GFont prv_get_cell_title_font(const MenuCellLayerConfig *config) {
  return config->title_font ?: prv_get_cell_font(TextStyleFont_MenuCellTitle);
}

static PBL_ALWAYS_INLINE GFont prv_get_cell_subtitle_font(const MenuCellLayerConfig *config) {
  return config->subtitle_font ?: prv_get_cell_font(TextStyleFont_MenuCellSubtitle);
}

static PBL_ALWAYS_INLINE GFont prv_get_cell_value_font(const MenuCellLayerConfig *config) {
  return config->value_font ?: prv_get_cell_title_font(config);
}

static PBL_ALWAYS_INLINE void prv_draw_icon(GContext *ctx, GBitmap *icon, const GRect *icon_frame,
                                            bool is_legacy2) {
  if (!is_legacy2) {
    bool tint_icon = (icon && (gbitmap_get_format(icon) == GBitmapFormat1Bit));
    if (tint_icon) {
      graphics_context_set_compositing_mode(ctx, GCompOpTint);
    } else if (ctx->draw_state.compositing_mode == GCompOpAssign) {
      graphics_context_set_compositing_mode(ctx, GCompOpSet);
    }
  }

  graphics_draw_bitmap_in_rect(ctx, icon, icon_frame);
}

#if PBL_RECT
static void prv_menu_cell_basic_draw_custom_rect(GContext *ctx, const Layer *cell_layer,
                                                 const MenuCellLayerConfig *config) {
  const GRect *bounds = &cell_layer->bounds;
  const bool is_legacy2 = process_manager_compiled_with_legacy2_sdk();

  const GFont title_font = prv_get_cell_title_font(config);
  const int16_t title_height = fonts_get_font_height(title_font);
  const GFont subtitle_font = prv_get_cell_subtitle_font(config);
  const int16_t subtitle_height = config->subtitle ? fonts_get_font_height(subtitle_font) : 0;
  const int16_t full_height = title_height + subtitle_height + 10;
  const int horizontal_margin = menu_cell_basic_horizontal_inset();
  const int vertical_margin = (bounds->size.h - full_height) / 2;
  int left_margin = 0;

  GRect box;
  const GAlign icon_align = (GAlign)config->icon_align;
  if (config->icon) {
    box = (GRect){
      .size = config->icon->bounds.size,
      .origin = bounds->origin,
    };

    if (is_legacy2) {
      static const GSize s_icon_size = {33, 44};
      if (icon_align == GAlignRight) {
        box.origin.x += bounds->size.w - (horizontal_margin + config->icon->bounds.size.w);
      } else {                                               // icon on left
        box.origin.x += ((config->icon->bounds.size.w & 1) + // Nudge odd-width icons one right
                         ((s_icon_size.w - config->icon->bounds.size.w) / 2));
      }
      box.origin.y += (s_icon_size.h - config->icon->bounds.size.h) / 2;
    } else {
      const GRect container_rect =
          grect_inset(*bounds, GEdgeInsets(vertical_margin, horizontal_margin));
      grect_align(&box, &container_rect, icon_align, true /* clip */);
      if ((icon_align == GAlignTopLeft) || (icon_align == GAlignTop) ||
          (icon_align == GAlignTopRight)) {
        // Offset by the cap offset to match round's icon-title delta
        box.origin.y += fonts_get_font_cap_offset(title_font);
      }
    }

    if (config->icon_box_model) {
      box.origin = gpoint_add(box.origin, config->icon_box_model->offset);
    }

    left_margin = box.origin.x;
    prv_draw_icon(ctx, config->icon, &box, is_legacy2);
  }

  box = *bounds;
  if (icon_align == GAlignRight) {
    left_margin = horizontal_margin;
    box.size.w -= config->icon->bounds.size.w;
  } else {
    left_margin = !config->icon ? horizontal_margin
                  : config->icon_form_fit
                      ? (left_margin + config->icon->bounds.size.w +
                         (config->icon_box_model ? config->icon_box_model->margin.w : 0))
                      : prv_title_subtitle_left_margin() + horizontal_margin;
  }
  box.origin.x += left_margin;
  box.size.w -= left_margin;

#ifdef CONFIG_PLATFORM_XTEINKX4PRO
  if (!prv_use_platform_default_size() && !config->value) {
    box.size.w = PBL_MAX(0, box.size.w - horizontal_margin);
  }
#endif
  GRect value_box = box;
  if (config->overflow_mode != GTextOverflowModeWordWrap) {
    box.origin.y += vertical_margin;
    box.size.h = title_height + 4;
    value_box.origin.y = box.origin.y;
  } else {
    // Value box is centered when drawing with GTextOverflowModeWordWrap.
    value_box.origin.y = PBL_MIN(box.size.h - full_height, title_height) / 2;
  }

  if (is_legacy2) {
    // Update the text color to Black for legacy apps - this is to maintain existing behavior for
    // 2.x compiled apps - no need to restore original since original 2.x did not do any restore
    ctx->draw_state.text_color = GColorBlack;
  }

  if (config->value && (icon_align != GAlignRight)) {
    value_box.size.w -= horizontal_margin;

    const GFont value_font = prv_get_cell_value_font(config);
    const GSize text_size =
        graphics_text_layout_get_max_used_size(ctx, config->value, value_font, value_box,
                                               config->overflow_mode, GTextAlignmentRight, nullptr);
    box.size.w -= (text_size.w + horizontal_margin * 2);
    graphics_draw_text(ctx, config->value, value_font, value_box, config->overflow_mode,
                       GTextAlignmentRight, nullptr);
  }

  // The highlighted cell of a system menu scrolls its overlong single line text sideways
  const bool scrolls = cell_layer->is_highlighted &&
                       config->overflow_mode != GTextOverflowModeWordWrap &&
                       menu_text_scroll_is_allowed();
  int16_t title_overflow = 0;
  int16_t subtitle_overflow = 0;
  int16_t scroll_offset = 0;
  if (scrolls) {
    title_overflow =
        config->title ? menu_text_scroll_get_overflow(ctx, config->title, title_font, &box) : 0;
    subtitle_overflow =
        config->subtitle ? menu_text_scroll_get_overflow(ctx, config->subtitle, subtitle_font, &box)
                         : 0;
    const int16_t overflow = PBL_MAX(title_overflow, subtitle_overflow);
    if (overflow > 0) {
      scroll_offset = menu_text_scroll_get_offset(cell_layer, overflow);
    }
  }

  if (config->title) {
    prv_draw_cell_text(ctx, config->title, title_font, &box, config->overflow_mode, title_overflow,
                       scroll_offset);
  }

  if (config->subtitle) {
#ifdef CONFIG_PLATFORM_XTEINKX4PRO
    if (!prv_use_platform_default_size() && !cell_layer->is_highlighted &&
        gcolor_equal(ctx->draw_state.text_color, system_theme_get_fg_color())) {
      graphics_context_set_text_color(
          ctx, system_theme_is_dark_mode() ? GColorLightGray : GColorDarkGray);
    }
#endif
    box.origin.y += title_height;
    box.size.h = subtitle_height + 4;
    prv_draw_cell_text(ctx, config->subtitle, subtitle_font, &box, config->overflow_mode,
                       subtitle_overflow, scroll_offset);
  }
}
#endif // PBL_RECT

#if PBL_ROUND
// This function duplicates `grect_inset()` but helps us save some stack space by using pointer
// arguments and always inlining the function
static PBL_ALWAYS_INLINE void prv_grect_inset(GRect *rect, GEdgeInsets *insets) {
  grect_standardize(rect);
  const int16_t new_width = rect->size.w - insets->left - insets->right;
  const int16_t new_height = rect->size.h - insets->top - insets->bottom;
  if (new_width < 0 || new_height < 0) {
    *rect = GRectZero;
  } else {
    *rect =
        GRect(rect->origin.x + insets->left, rect->origin.y + insets->top, new_width, new_height);
  }
}

static PBL_ALWAYS_INLINE bool prv_should_render_subtitle_round(const MenuCellLayerConfig *config,
                                                               bool is_selected) {
  // If the cell isn't selected and there's no value text, then no subtitle text should be shown
  return ((is_selected || config->value) && (config->subtitle != nullptr));
}

static PBL_ALWAYS_INLINE GRect prv_menu_cell_basic_draw_custom_one_column_round(
    GContext *ctx, const GRect *cell_layer_bounds, const MenuCellLayerConfig *config,
    GTextAlignment text_alignment, GAlign container_alignment, bool is_selected) {
  if (!cell_layer_bounds) {
    return GRectZero;
  }

  const GFont title_font = prv_get_cell_title_font(config);
  const uint8_t title_font_height = fonts_get_font_height(title_font);
  GSize cell_layer_bounds_size = cell_layer_bounds->size;

  // Bail out if we can't even fit a single line of the title
  if (title_font_height > cell_layer_bounds_size.h) {
    return GRectZero;
  }

  // Initialize our subtitle text height and icon frame size to 0 since we don't know yet if we will
  // render them
  int16_t subtitle_text_frame_height = 0;
  GSize icon_frame_size = GSizeZero;

  const GFont subtitle_font = prv_get_cell_subtitle_font(config);
  const bool render_subtitle = prv_should_render_subtitle_round(config, is_selected);
  if (render_subtitle) {
    subtitle_text_frame_height = fonts_get_font_height(subtitle_font);
  }
  const int subtitle_text_cap_offset =
      (config->subtitle) ? fonts_get_font_cap_offset(subtitle_font) : 0;

  const GAlign icon_align = (GAlign)config->icon_align;
  const bool render_icon = ((config->icon != nullptr) && (icon_align != GAlignRight));
  const GSize icon_bitmap_size = config->icon ? config->icon->bounds.size : GSizeZero;
  if (render_icon) {
    icon_frame_size = icon_bitmap_size;
    if (config->icon_box_model) {
      icon_frame_size = gsize_add(icon_frame_size, config->icon_box_model->margin);
    }
  }

  const bool can_use_two_lines_for_title = !(render_subtitle || render_icon);
  const bool can_use_many_lines_for_title = (config->overflow_mode == GTextOverflowModeWordWrap);
  const int16_t initial_title_text_lines = can_use_two_lines_for_title ? 2 : 1;
  int16_t title_text_frame_height =
      can_use_many_lines_for_title ? graphics_text_layout_get_text_height(
                                         ctx, config->title, title_font, cell_layer_bounds_size.w,
                                         config->overflow_mode, text_alignment)
                                   : title_font_height * initial_title_text_lines;
  const int title_text_cap_offset = (config->title) ? fonts_get_font_cap_offset(title_font) : 0;

  int16_t container_height = title_text_frame_height + subtitle_text_frame_height;
  if (icon_align == GAlignTop) {
    // The icon is rendered above the others, add to container height
    container_height += icon_frame_size.h;
  } else if (icon_frame_size.h > cell_layer_bounds_size.h) {
    // The icon is rendered beside but does not fit, cut it out
    icon_frame_size = GSizeZero;
  }
  if (container_height > cell_layer_bounds_size.h) {
    // If we couldn't fit one line of title, subtitle, and icon, try cutting out the icon
    if (icon_align == GAlignTop) {
      container_height -= icon_frame_size.h;
    }
    if (container_height > cell_layer_bounds_size.h) {
      // If we couldn't fit one title line and the subtitle, try cutting out the subtitle instead
      container_height = title_text_frame_height + icon_frame_size.h;
      if (container_height > cell_layer_bounds_size.h) {
        // If we couldn't fit just the title and icon, try just two lines for the title
        container_height = title_font_height * 2;
        if (container_height > cell_layer_bounds_size.h) {
          // If we couldn't fit two title lines, just use one title line
          title_text_frame_height = title_font_height;
        } else {
          title_text_frame_height = container_height;
        }
        subtitle_text_frame_height = 0;
        if (icon_align == GAlignTop) {
          icon_frame_size = GSizeZero;
        }
      } else {
        subtitle_text_frame_height = 0;
      }
    } else {
      icon_frame_size = GSizeZero;
    }
  }

  // We'll reuse this rect to conserve stack space; here it is used as the title text frame
  GRect rect = (GRect){
    .origin = cell_layer_bounds->origin,
    .size = GSize(cell_layer_bounds_size.w, title_text_frame_height),
  };

  // Update the title text frame's height using the max used size of the title text because we
  // might only have one line of text to render even though we have space for two lines
  title_text_frame_height =
      graphics_text_layout_get_max_used_size(ctx, config->title, title_font, rect,
                                             config->overflow_mode, text_alignment, nullptr)
          .h;
  // Calculate the final container height and create a rectangle for it
  container_height = title_text_frame_height + subtitle_text_frame_height;
  const bool icon_on_left = ((icon_align == GAlignLeft) || (icon_align == GAlignTopLeft));
  if (icon_align == GAlignTop) {
    // The icon is on its own line at the top, extend accordingly
    container_height += icon_frame_size.h;
  } else if (render_icon && (icon_align == GAlignLeft)) {
    // Let the icon extend the container height if it's taller than the title/subtitle combo
    container_height = PBL_MAX(icon_frame_size.h, container_height);
  }
  GRect container_rect = (GRect){.size = GSize(cell_layer_bounds_size.w, container_height)};

  // Align the container rect in the cell
  grect_align(&container_rect, cell_layer_bounds, container_alignment, true /* clip */);

  // Here we reuse rect as the icon frame
  rect.size = icon_frame_size;
  // Align the icon frame (which might have zero height) at the top center of the container
  grect_align(&rect, &container_rect, icon_align, true /* clip */);

  // Save the title origin y before re-purposing container_rect
  int title_text_frame_origin_y = container_rect.origin.y;

  // Draw the icon (if one was provided and we have room for it)
  if (render_icon && !gsize_equal(&rect.size, &GSizeZero)) {
    // Only draw the icon if it fits within the cell
    if (gsize_equal(&rect.size, &icon_frame_size)) {
      // round has never worked with legacy2 apps
      static const bool is_legacy2 = false;
      // Reuse container_rect as icon frame
      container_rect = (GRect){
        .origin = rect.origin,
        .size = icon_bitmap_size,
      };
      if (config->icon_box_model) {
        container_rect.origin = gpoint_add(container_rect.origin, config->icon_box_model->offset);
      }
      prv_draw_icon(ctx, config->icon, &container_rect, is_legacy2);
    }
  }

  int cell_layer_bounds_origin_x = cell_layer_bounds->origin.x;
  // Move the title and subtitle closer together to match designs
  const int16_t icon_on_left_title_subtitle_vertical_spacing_offset = -3;
  if (icon_align == GAlignTop) {
    // Set the title text's frame origin at the bottom of the icon's frame
    title_text_frame_origin_y = grect_get_max_y(&rect);
  } else if (icon_on_left) {
    // Move content to the right for the icon on the left
    cell_layer_bounds_origin_x = grect_get_max_x(&rect);
    cell_layer_bounds_size.w -= cell_layer_bounds_origin_x - cell_layer_bounds->origin.x;

    if (icon_align == GAlignLeft) {
      // Vertically center the title and subtitle within the container
      title_text_frame_origin_y =
          cell_layer_bounds->origin.y +
          ((cell_layer_bounds->size.h - title_text_frame_height - subtitle_text_frame_height - 1) /
           2);
      if (subtitle_text_frame_height) {
        title_text_frame_origin_y -= icon_on_left_title_subtitle_vertical_spacing_offset;
      }
    }
  }

  // Draw the subtitle (if one was provided and we have room), taking into account the cap offset
  if (render_subtitle && (subtitle_text_frame_height != 0)) {
    int16_t subtitle_text_frame_origin_y =
        (int16_t)(title_text_frame_origin_y + title_text_frame_height - subtitle_text_cap_offset);
    if (icon_align == GAlignLeft) {
      subtitle_text_frame_origin_y += icon_on_left_title_subtitle_vertical_spacing_offset;
    }
    // Reuse rect as the subtitle text frame
    rect = (GRect){
      .origin = GPoint(cell_layer_bounds_origin_x, subtitle_text_frame_origin_y),
      .size = GSize(cell_layer_bounds_size.w, subtitle_text_frame_height)
    };
    graphics_draw_text(ctx, config->subtitle, subtitle_font, rect, config->overflow_mode,
                       text_alignment, nullptr);
  }

  // Draw the title, which we're guaranteed to have room for because otherwise we would have bailed
  // out at the beginning of this function
  // Reuse rect as the title text frame
  rect = (GRect){
    .origin = GPoint(cell_layer_bounds_origin_x, title_text_frame_origin_y),
    .size = GSize(cell_layer_bounds_size.w, title_text_frame_height)
  };
  // Accumulate the cap offsets we need to position the title properly
  int cap_offsets_to_apply = title_text_cap_offset;
  if ((icon_align == GAlignLeft) && subtitle_text_frame_height) {
    cap_offsets_to_apply += subtitle_text_cap_offset;
  }
  rect.origin.y -= cap_offsets_to_apply;
  graphics_draw_text(ctx, config->title, title_font, rect, config->overflow_mode, text_alignment,
                     nullptr);
  // Add back the cap offset so functions that use the returned title text frame can position
  // themselves using the actual frame
  rect.origin.y += cap_offsets_to_apply;
  return rect;
}

static PBL_ALWAYS_INLINE void prv_menu_cell_basic_draw_custom_two_columns_round(
    GContext *ctx, const GRect *cell_layer_bounds, const MenuCellLayerConfig *config,
    bool is_selected) {
  if (!cell_layer_bounds) {
    return;
  }

  const GSize icon_size = config->icon ? config->icon->bounds.size : GSizeZero;

  // Calculate the size used by the value or icon on the right
  // NOTE: If a value and icon is provided we only draw the value so we can re-use this function for
  // drawing "icon on right" and "value"
  GSize right_element_size;
  const GFont value_font = prv_get_cell_value_font(config);
  if (config->value) {
    right_element_size =
        graphics_text_layout_get_max_used_size(ctx, config->value, value_font, *cell_layer_bounds,
                                               config->overflow_mode, GTextAlignmentRight, nullptr);
  } else {
    right_element_size = icon_size;
  }

  // We reuse this rect to save stack space; here it is the rect of the left column content
  GRect rect = *cell_layer_bounds;
  prv_grect_inset(&rect, &GEdgeInsets(0, right_element_size.w, 0, 0));
  // We overwrite rect to store the rect of the title text frame drawn in the one-column function
  rect = prv_menu_cell_basic_draw_custom_one_column_round(ctx, &rect, config, GTextAlignmentLeft,
                                                          GAlignLeft, is_selected);
  // Don't draw the right element if we couldn't draw the title in the left column
  if (grect_equal(&rect, &GRectZero)) {
    return;
  }

  // Now we store the right element frame in rect
  rect =
      (GRect){.origin = GPoint(grect_get_max_x(&rect), rect.origin.y), .size = right_element_size};

  if (config->value) {
    rect.origin.y -= fonts_get_font_cap_offset(value_font);
    graphics_draw_text(ctx, config->value, value_font, rect, config->overflow_mode,
                       GTextAlignmentRight, nullptr);
  } else {
    // Only draw the icon if it fits within the cell after aligning it center right
    grect_clip(&rect, cell_layer_bounds);
    grect_align(&rect, cell_layer_bounds, GAlignRight, true);
    if (gsize_equal(&rect.size, &icon_size)) {
      // round has never worked with legacy2 apps
      static const bool is_legacy2 = false;
      if (config->icon_box_model) {
        rect.origin = gpoint_add(rect.origin, config->icon_box_model->offset);
      }
      prv_draw_icon(ctx, config->icon, &rect, is_legacy2);
    }
  }
}

static PBL_ALWAYS_INLINE void prv_menu_cell_basic_draw_custom_round(
    GContext *ctx, const Layer *cell_layer, const MenuCellLayerConfig *config) {
  const bool cell_is_selected = menu_cell_layer_is_highlighted(cell_layer);
  const bool draw_two_columns =
      (config->value || (config->icon && ((GAlign)config->icon_align == GAlignRight)));

  // Determine appropriate insets to match designs
  GRect cell_layer_bounds = cell_layer->bounds;
  const int16_t horizontal_inset = (cell_is_selected && !draw_two_columns)
                                       ? MENU_CELL_ROUND_FOCUSED_HORIZONTAL_INSET
                                       : MENU_CELL_ROUND_UNFOCUSED_HORIZONTAL_INSET;
  prv_grect_inset(&cell_layer_bounds, &GEdgeInsets(0, horizontal_inset + config->horizontal_inset));

  if (draw_two_columns) {
    prv_menu_cell_basic_draw_custom_two_columns_round(ctx, &cell_layer_bounds, config,
                                                      cell_is_selected);
  } else {
    prv_menu_cell_basic_draw_custom_one_column_round(
        ctx, &cell_layer_bounds, config, GTextAlignmentCenter, GAlignCenter, cell_is_selected);
  }
}
#endif // PBL_ROUND

static PBL_ALWAYS_INLINE void prv_draw_cell(GContext *ctx, const Layer *cell_layer,
                                            const MenuCellLayerConfig *config) {
  PBL_IF_RECT_ELSE(prv_menu_cell_basic_draw_custom_rect, prv_menu_cell_basic_draw_custom_round)(
      ctx, cell_layer, config);
}

void menu_cell_layer_draw(GContext *ctx, const Layer *cell_layer,
                          const MenuCellLayerConfig *config) {
  prv_draw_cell(ctx, cell_layer, config);
}

static PBL_ALWAYS_INLINE void prv_draw_basic(GContext *ctx, const Layer *cell_layer,
                                             GFont const title_font, const char *title,
                                             GFont const value_font, const char *value,
                                             GFont const subtitle_font, const char *subtitle,
                                             GBitmap *icon, bool icon_on_right,
                                             GTextOverflowMode overflow_mode) {
  MenuCellLayerConfig config = {
    .title_font = title_font,
    .subtitle_font = subtitle_font,
    .value_font = value_font,
    .title = title,
    .subtitle = subtitle,
    .value = value,
    .icon = icon,
    .icon_align = icon_on_right
                      ? MenuCellLayerIconAlign_Right
                      : PBL_IF_RECT_ELSE(MenuCellLayerIconAlign_Left, MenuCellLayerIconAlign_Top),
    .overflow_mode = overflow_mode,
  };
  prv_draw_cell(ctx, cell_layer, &config);
}

void menu_cell_basic_draw_custom(GContext *ctx, const Layer *cell_layer, GFont const title_font,
                                 const char *title, GFont const value_font, const char *value,
                                 GFont const subtitle_font, const char *subtitle, GBitmap *icon,
                                 bool icon_on_right, GTextOverflowMode overflow_mode) {
  prv_draw_basic(ctx, cell_layer, title_font, title, value_font, value, subtitle_font, subtitle,
                 icon, icon_on_right, overflow_mode);
}

void menu_cell_basic_draw_icon_right(GContext *ctx, const Layer *cell_layer, const char *title,
                                     const char *subtitle, GBitmap *icon) {
  prv_draw_basic(ctx, cell_layer, nullptr, title, nullptr, nullptr, nullptr, subtitle, icon, true,
                 GTextOverflowModeFill);
}

void menu_cell_basic_draw(GContext *ctx, const Layer *cell_layer, const char *title,
                          const char *subtitle, GBitmap *icon) {
  prv_draw_basic(ctx, cell_layer, nullptr, title, nullptr, nullptr, nullptr, subtitle, icon, false,
                 GTextOverflowModeFill);
}

//////////////////////
// Title menu cell

void menu_cell_title_draw(GContext *ctx, const Layer *cell_layer, const char *title) {
  // Title:
  if (title) {
    const bool is_legacy2 = process_manager_compiled_with_legacy2_sdk();
    if (is_legacy2) {
      // Update the text color to Black for legacy apps - this is to maintain existing behavior for
      // 2.x compiled apps - no need to restore original since original 2.x did not do any restore
      graphics_context_set_text_color(ctx, GColorBlack);
    }
    GFont font = fonts_get_system_font(FONT_KEY_GOTHIC_28);
    GRect box = cell_layer->bounds;
    box.origin.x = 3;
    box.origin.y -= 4;
    box.size.w -= 3;
    graphics_draw_text(ctx, title, font, box, GTextOverflowModeFill, GTextAlignmentLeft, nullptr);
  }
}

//////////////////////
// Basic header cell

void menu_cell_basic_header_draw(GContext *ctx, const Layer *cell_layer, const char *title) {
  // Title:
  if (title) {
    const bool is_legacy2 = process_manager_compiled_with_legacy2_sdk();
    if (is_legacy2) {
      // Update the text color to Black for legacy apps - this is to maintain existing behavior for
      // 2.x compiled apps - no need to restore original since original 2.x did not do any restore
      graphics_context_set_text_color(ctx, GColorBlack);
    }
    GFont font = fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD);
    GRect box = cell_layer->bounds;
    // Pixel nudging...
    box.origin.x += 2;
    box.origin.y -= 1;
    graphics_draw_text(ctx, title, font, box, GTextOverflowModeFill, GTextAlignmentLeft, nullptr);
  }
}
