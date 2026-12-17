/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "reader_light.h"

#ifdef CONFIG_PLATFORM_XTEINKX4PRO
#include <stdio.h>

#include <pbl/i18n/i18n.h>
#include <pbl/util/trig.h>

#include <applib/ui/ui.h>

GRect reader_light_target(int width) {
  // Keep the right edge free for the display counter.
  return GRect(width - 200, 0, 136, READER_MENU_HEADER_HEIGHT - 3);
}

void reader_light_draw(Layer *layer, GContext *ctx, int light_level) {
  const bool enabled = light_level >= 0;
  const GRect target = reader_light_target(layer->bounds.size.w);
  const GColor ink = enabled ? GColorWhite : GColorBlack;
  GRect button = grect_inset(target, GEdgeInsets(12, 3));
  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_fill_round_rect(ctx, &button, 14, GCornersAll);
  if (!enabled) {
    graphics_context_set_fill_color(ctx, GColorWhite);
    graphics_fill_round_rect_by_value(ctx, grect_inset(button, GEdgeInsets(2)), 12, GCornersAll);
  }
  const GPoint center = GPoint(button.origin.x + 30, button.origin.y + button.size.h / 2);
  graphics_context_set_fill_color(ctx, ink);
  graphics_fill_circle(ctx, center, 9);
  graphics_context_set_stroke_color(ctx, ink);
  graphics_context_set_stroke_width(ctx, 3);
  for (int i = 0; i < 8; i++) {
    const int angle = TRIG_MAX_ANGLE * i / 8;
    const int dx = cos_lookup(angle), dy = sin_lookup(angle);
    graphics_draw_line(
        ctx, GPoint(center.x + 14 * dx / TRIG_MAX_RATIO, center.y + 14 * dy / TRIG_MAX_RATIO),
        GPoint(center.x + 18 * dx / TRIG_MAX_RATIO, center.y + 18 * dy / TRIG_MAX_RATIO));
  }
  graphics_context_set_stroke_width(ctx, 1);
  char value[8];
  snprintf(value, sizeof(value), "%d%%", light_level);
  graphics_context_set_text_color(ctx, ink);
  graphics_draw_text(
      ctx, enabled ? value : pbl_i18n_get("Off", layer),
      fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD),
      GRect(button.origin.x + 46, button.origin.y + 6, button.size.w - 50, button.size.h - 6),
      GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, nullptr);
}
#endif
