/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "x4_ios_keyboard.h"

#if CHAT_X4_NATIVE_KB

#include "ios_autocorrect.h"
#include "x4_reply_layout.h"

_Static_assert(X4_REPLY_CAPACITY == X4_REPLY_MAX_BYTES + 1);

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include <pbl/drivers/touch.h>
#include <pbl/kernel/time.h>
#include <pbl/services/compositor/compositor_private.h>

#include <applib/app_timer.h>
#include <applib/graphics/framebuffer.h>
#include <applib/graphics/graphics.h>
#include <applib/graphics/graphics_private.h>
#include <kernel/pebble_tasks.h>
#ifdef CONFIG_READER_TYPED_REPLY
#include <applib/ui/recognizer/recognizer_manager.h>
#include <kernel/ui/modals/modal_manager.h>
#endif
#if defined(CONFIG_SOC_POSIX)
#include <process_management/process_manager.h>
#endif

#define KB_FB_W   480
#define KB_FB_H   400
#define KB_BOT_Y0 400

/* Bottom-half (480x400, local ly = 0..399) layout matching ios_autocorrect.h key centers:
 *   ly =   0..22 : Slim header strip (mode label + Hide pill)
 *   ly =  25..73 : Rounded iMessage composer input pill + circular Send arrow
 *   ly =  77..111: 3-slot iOS QuickType autocorrect / prediction bar
 *   ly = 112..399: 4-row crisp B/W iPhone Light keyboard (42x56 keys) */
#define PILL_X  12
#define PILL_Y  X4_KB_FIELD_Y
#define PILL_W  456
#define PILL_H  X4_KB_FIELD_H
#define PILL_R  22
#define SEND_CX 442
#define SEND_CY (PILL_Y + PILL_H / 2)
#define SEND_R  17

#define QT_Y0     77
#define QT_H      34
#define QT_SLOT_W (KB_FB_W / 3)

#define TRAY_Y0   112
#define KEY_H     56
#define ROW_PITCH 70
#define ROW0_Y    120
#define ROW1_Y    (ROW0_Y + ROW_PITCH)
#define ROW2_Y    (ROW1_Y + ROW_PITCH)
#define ROW3_Y    (ROW2_Y + ROW_PITCH)
#define KEY_R     8

#ifdef CONFIG_DISPLAY_T5
#include <pbl/drivers/touch/t5.h>
#define TOUCH_Y_BIAS 0
#else
#define TOUCH_Y_BIAS         (-5)
#endif
#define TOUCH_DRAG_SQ        (15 * 15)
#define DOUBLE_SHIFT_MS      400U
#define POPUP_DISMISS_MS     90U
#define BKSP_REPEAT_DELAY_MS 380U
#define BKSP_REPEAT_MS       110U
#define TYPING_SETTLE_MS     750U

typedef enum {
  KEY_CHAR = 0,
  KEY_SHIFT,
  KEY_BKSP,
  KEY_PAGE_123,
  KEY_PAGE_SYM,
  KEY_SPACE,
  KEY_RETURN,
} kb_key_kind_t;

typedef struct {
  int16_t x, y, w, h;
  kb_key_kind_t kind;
  char ch;
  const char *label;
} kb_key_t;

typedef struct {
  uint32_t *words;
  int words_per_row;
  int full_h;
  int extra_h;
} native_fb_t;

typedef enum {
  HIT_NONE = 0,
  HIT_HIDE,
  HIT_SEND_BTN,
  HIT_QT_SLOT,
  HIT_KEY,
} hit_area_t;

typedef struct {
  bool open;
  bool editing;
  int extra_h;
  char *draft;
  size_t draft_cap;
  char mode_label[24];
  char placeholder[24];
  X4IosKbCallbacks cbs;
  X4ReplyLayout layout;

  uint8_t page; /* 0=ABC, 1=123, 2=#+= */
  bool shift_once;
  bool caps_lock;
  uint64_t last_shift_ms;

  /* Active touch / visual feedback state */
  hit_area_t down_area;
  int down_slot;
  int pressed_idx;
  kb_key_kind_t pressed_kind;
  char pressed_ch;
  uint8_t pressed_page;
  int16_t down_raw_x;
  int16_t down_raw_y;
#ifdef CONFIG_DISPLAY_T5
  int16_t candidate;
  uint16_t candidate_since;
#endif
  int16_t down_tx;
  int16_t down_eff_ly;
  bool down_active;
  bool down_committed;

  /* Teardrop key callout popup */
  bool popup_active;
  uint8_t popup_page;
  uint8_t popup_key_idx;
  char popup_glyph;
  AppTimer *popup_timer;
  AppTimer *bksp_timer;
  AppTimer *settle_timer;

  /* Autocorrect + Bayesian touch-coordinate buffer + Backspace undo */
  ios_ac_result_t ac;
  uint8_t next_bonus[26];
  int16_t word_tx[16];
  int16_t word_ly[16];
  uint8_t word_has_xy[16];
  int word_xy_len;
  bool undo_valid;
  size_t undo_pos;
  size_t undo_new_len;
  char undo_raw[24];
} KeyboardState;

// A notification can cover an app with its own open keyboard and live timers.
static KeyboardState s_app_keyboard;
#ifdef CONFIG_READER_TYPED_REPLY
static KeyboardState s_modal_keyboard;
#define s_kb \
  (*(pebble_task_get_current() == PebbleTask_KernelMain ? &s_modal_keyboard : &s_app_keyboard))
#else
#define s_kb s_app_keyboard
#endif

void *x4_ios_kb_context(void) {
  return s_kb.open ? s_kb.cbs.context : NULL;
}

bool x4_ios_kb_is_open(void) {
  return s_kb.open;
}

static void prv_set_fast(bool enable) {
#ifdef CONFIG_READER_TYPED_REPLY
  if (pebble_task_get_current() == PebbleTask_KernelMain) {
    modal_manager_get_recognizer_manager()->keyboard_typing = enable;
    return;
  }
#endif
  if (pebble_task_get_current() == PebbleTask_App) {
    compositor_display_set_app_fast(enable);
  }
}

/* --- Integer Geometry Helpers (no libm dependency) --- */

static int prv_isqrt(int n) {
  if (n <= 0)
    return 0;
  unsigned int x = (unsigned int)n;
  unsigned int r = 0;
  unsigned int bit = 1U << 30;
  while (bit > x)
    bit >>= 2;
  while (bit != 0) {
    if (x >= r + bit) {
      x -= r + bit;
      r = (r >> 1) + bit;
    } else {
      r >>= 1;
    }
    bit >>= 2;
  }
  return (int)r;
}

static int prv_corner_inset(int r, int d) {
  if (r <= 0 || d >= r)
    return 0;
  /* Scaled by 2 for 0.5px precision: dy = 2*(r - d) - 1, R = 2*r */
  int dy2 = 2 * (r - d) - 1;
  int r2 = 2 * r;
  int rem = r2 * r2 - dy2 * dy2;
  int sq = prv_isqrt(rem > 0 ? rem : 0);
  int inset = (r2 - sq + 1) / 2;
  return inset < 0 ? 0 : inset;
}

/* --- Direct 1:1 Native 480x800 1-bit Framebuffer Drawing (bottom half y = 400..799) --- */

static inline void prv_set_px(const native_fb_t *fb, int x, int ly, bool white) {
  int py = KB_BOT_Y0 + ly;
  if ((unsigned)x >= KB_FB_W || ly < -fb->extra_h || ly >= KB_FB_H || py >= fb->full_h)
    return;
  uint32_t *w = &fb->words[py * fb->words_per_row + (x >> 5)];
  uint32_t bit = 1U << (x & 31);
  if (white) {
    *w |= bit;
  } else {
    *w &= ~bit;
  }
}

static void prv_fill_hline(const native_fb_t *fb, int x0, int x1, int ly, bool white) {
  int py = KB_BOT_Y0 + ly;
  if (ly < -fb->extra_h || ly >= KB_FB_H || py >= fb->full_h)
    return;
  if (x0 < 0)
    x0 = 0;
  if (x1 >= KB_FB_W)
    x1 = KB_FB_W - 1;
  if (x0 > x1)
    return;

  uint32_t *row = fb->words + py * fb->words_per_row;
  int w0 = x0 >> 5;
  int w1 = x1 >> 5;
  uint32_t m0 = 0xFFFFFFFFU << (x0 & 31);
  uint32_t m1 = 0xFFFFFFFFU >> (31 - (x1 & 31));
  if (w0 == w1) {
    uint32_t m = m0 & m1;
    if (white)
      row[w0] |= m;
    else
      row[w0] &= ~m;
    return;
  }
  if (white)
    row[w0] |= m0;
  else
    row[w0] &= ~m0;
  uint32_t fill = white ? 0xFFFFFFFFU : 0x00000000U;
  for (int w = w0 + 1; w < w1; ++w) {
    row[w] = fill;
  }
  if (white)
    row[w1] |= m1;
  else
    row[w1] &= ~m1;
}

static void prv_fill_rect(const native_fb_t *fb, int x, int y, int w, int h, bool white) {
  for (int row = y; row < y + h; ++row) {
    prv_fill_hline(fb, x, x + w - 1, row, white);
  }
}

static void prv_draw_round_rect(const native_fb_t *fb, int x, int y, int w, int h, int r,
                                bool white) {
  if (r * 2 > w)
    r = w / 2;
  if (r * 2 > h)
    r = h / 2;
  for (int dy = 0; dy < h; ++dy) {
    int inset = 0;
    if (dy < r)
      inset = prv_corner_inset(r, dy);
    else if (h - 1 - dy < r)
      inset = prv_corner_inset(r, h - 1 - dy);
    prv_fill_hline(fb, x + inset, x + w - 1 - inset, y + dy, white);
  }
}

static void prv_draw_round_rect_border(const native_fb_t *fb, int x, int y, int w, int h, int r,
                                       int bw, bool fill_white, bool border_white) {
  prv_draw_round_rect(fb, x, y, w, h, r, border_white);
  if (w > 2 * bw && h > 2 * bw) {
    prv_draw_round_rect(fb, x + bw, y + bw, w - 2 * bw, h - 2 * bw, r > bw ? r - bw : 0,
                        fill_white);
  }
}

static void prv_draw_circle(const native_fb_t *fb, int cx, int cy, int r, bool white) {
  for (int dy = -r; dy <= r; ++dy) {
    int dx = prv_isqrt(r * r - dy * dy);
    prv_fill_hline(fb, cx - dx, cx + dx, cy + dy, white);
  }
}

static void prv_draw_glyph_clipped(const native_fb_t *fb, const ios_x4_font_t *font, char ch,
                                   int pen_x, int baseline_y, bool fg_white, bool dither_gray,
                                   int clip_x0, int clip_x1) {
  if (ch < 32 || ch > 126)
    return;
  const ios_x4_glyph_t *g = &font->glyphs[(unsigned)(ch - 32)];
  if (!g->w || !g->h)
    return;
  const unsigned row_bytes = (g->w + 3U) / 4U;
  const uint8_t *data = font->data + g->offset;
  const int gx0 = pen_x + g->xoff;
  const int gy0 = baseline_y + g->yoff;
  for (unsigned ry = 0; ry < g->h; ++ry) {
    int py = gy0 + (int)ry;
    if (py < -s_kb.extra_h || py >= KB_FB_H)
      continue;
    const uint8_t *row = data + ry * row_bytes;
    for (unsigned rx = 0; rx < g->w; ++rx) {
      int px = gx0 + (int)rx;
      if (px < clip_x0 || px >= clip_x1)
        continue;
      unsigned a = (row[rx >> 2] >> ((rx & 3U) * 2U)) & 3U;
      if (a < 2U)
        continue;
      if (dither_gray && ((px ^ py) & 1))
        continue;
      prv_set_px(fb, px, py, fg_white);
    }
  }
}

static int prv_measure_text(const ios_x4_font_t *font, const char *s) {
  int w = 0;
  for (; *s; ++s) {
    if (*s < 32 || *s > 126)
      continue;
    w += font->glyphs[(unsigned)(*s - 32)].adv;
  }
  return w;
}

static void prv_draw_text_line(const native_fb_t *fb, const ios_x4_font_t *font, const char *s,
                               int x, int baseline_y, bool fg_white, bool dither_gray, int clip_x0,
                               int clip_x1) {
  int pen = x;
  for (; *s; ++s) {
    if (*s < 32 || *s > 126)
      continue;
    prv_draw_glyph_clipped(fb, font, *s, pen, baseline_y, fg_white, dither_gray, clip_x0, clip_x1);
    pen += font->glyphs[(unsigned)(*s - 32)].adv;
  }
}

static void prv_draw_centered_char(const native_fb_t *fb, const ios_x4_font_t *font, char ch,
                                   int cx, int cy, bool fg_white, bool align_lower,
                                   bool optical_center) {
  if (ch < 32 || ch > 126)
    return;
  const ios_x4_glyph_t *g = &font->glyphs[(unsigned)(ch - 32)];
  int pen_x = cx - ((int)g->w / 2) - g->xoff;
  int baseline_y;
  if (optical_center || ch == '-' || ch == '_' || ch == '.' || ch == ',' || ch == '\'' ||
      ch == '"') {
    baseline_y = cy - (g->yoff + (int)g->h / 2);
  } else {
    int ref_top = (align_lower && ch >= 'a' && ch <= 'z') ? font->x_top : font->cap_top;
    baseline_y = cy - ref_top / 2;
  }
  prv_draw_glyph_clipped(fb, font, ch, pen_x, baseline_y, fg_white, false, 0, KB_FB_W);
}

static void prv_draw_centered_label(const native_fb_t *fb, const ios_x4_font_t *font, const char *s,
                                    int cx, int cy, bool fg_white, int clip_x0, int clip_x1) {
  int w = prv_measure_text(font, s);
  int pen_x = cx - w / 2;
  if (pen_x < clip_x0)
    pen_x = clip_x0;
  int baseline_y = cy - font->cap_top / 2;
  prv_draw_text_line(fb, font, s, pen_x, baseline_y, fg_white, false, clip_x0, clip_x1);
}

static void prv_draw_shift_icon(const native_fb_t *fb, int cx, int cy, bool filled, bool caps,
                                bool fg_white) {
  const int top = cy - 12;
  for (int dy = 0; dy < 12; ++dy) {
    int hw = dy;
    int y = top + dy;
    if (filled) {
      prv_fill_hline(fb, cx - hw, cx + hw, y, fg_white);
    } else if (dy < 2) {
      prv_fill_hline(fb, cx - hw, cx + hw, y, fg_white);
    } else {
      prv_fill_hline(fb, cx - hw, cx - hw + 2, y, fg_white);
      prv_fill_hline(fb, cx + hw - 2, cx + hw, y, fg_white);
    }
  }
  if (!filled) {
    prv_fill_hline(fb, cx - 11, cx - 5, top + 12, fg_white);
    prv_fill_hline(fb, cx - 11, cx - 5, top + 13, fg_white);
    prv_fill_hline(fb, cx + 5, cx + 11, top + 12, fg_white);
    prv_fill_hline(fb, cx + 5, cx + 11, top + 13, fg_white);
  } else {
    prv_fill_hline(fb, cx - 11, cx + 11, top + 12, fg_white);
  }
  int stem_h = caps ? 7 : 9;
  for (int dy = 12; dy < 12 + stem_h; ++dy) {
    int y = top + dy;
    if (filled) {
      prv_fill_hline(fb, cx - 5, cx + 5, y, fg_white);
    } else {
      prv_fill_hline(fb, cx - 5, cx - 3, y, fg_white);
      prv_fill_hline(fb, cx + 3, cx + 5, y, fg_white);
    }
  }
  prv_fill_hline(fb, cx - 5, cx + 5, top + 12 + stem_h, fg_white);
  prv_fill_hline(fb, cx - 5, cx + 5, top + 13 + stem_h, fg_white);
  if (caps) {
    prv_fill_hline(fb, cx - 6, cx + 6, top + 24, fg_white);
    prv_fill_hline(fb, cx - 6, cx + 6, top + 25, fg_white);
  }
}

static void prv_draw_bksp_icon(const native_fb_t *fb, int cx, int cy, bool inverted) {
  const int half_h = 10;
  const int left_tip = cx - 15;
  const int body_l = cx - 6;
  const int body_r = cx + 14;
  const bool outline = inverted; /* true = white on black, false = black on white */
  const bool fill = !inverted;

  for (int dy = -half_h; dy <= half_h; ++dy) {
    int ady = dy < 0 ? -dy : dy;
    int xl = left_tip + (ady * (body_l - left_tip) + half_h / 2) / half_h;
    int xr = body_r - (ady >= half_h - 1 ? 1 : 0);
    int y = cy + dy;
    if (ady >= half_h - 1) {
      prv_fill_hline(fb, xl, xr, y, outline);
    } else {
      prv_fill_hline(fb, xl, xr, y, fill);
      prv_fill_hline(fb, xl, xl + 2, y, outline);
      prv_fill_hline(fb, xr - 1, xr, y, outline);
    }
  }
  int xcx = cx + 4;
  for (int d = -4; d <= 4; ++d) {
    prv_fill_hline(fb, xcx + d - 1, xcx + d, cy + d, outline);
    prv_fill_hline(fb, xcx - d - 1, xcx - d, cy + d, outline);
  }
}

static void prv_draw_send_arrow(const native_fb_t *fb, int cx, int cy, bool fg_white) {
  for (int dy = -7; dy <= 7; ++dy) {
    prv_fill_hline(fb, cx - 1, cx + 1, cy + dy, fg_white);
  }
  for (int d = 0; d <= 5; ++d) {
    prv_fill_hline(fb, cx - d - 1, cx - d + 1, cy - 7 + d, fg_white);
    prv_fill_hline(fb, cx + d - 1, cx + d + 1, cy - 7 + d, fg_white);
  }
}

/* --- iPhone Key Layout (exact 480x400 geometry matching ios_autocorrect.h) --- */

static unsigned prv_build_page_keys(uint8_t page, bool upper, kb_key_t *out) {
  unsigned n = 0;
  if (page == 0) {
    static const char r0[] = "qwertyuiop";
    static const char r1[] = "asdfghjkl";
    static const char r2[] = "zxcvbnm";
    for (int i = 0; i < 10; ++i) {
      char c = upper ? (char)(r0[i] - 32) : r0[i];
      out[n++] = (kb_key_t){(int16_t)(8 + i * 47), ROW0_Y, 42, KEY_H, KEY_CHAR, c, NULL};
    }
    for (int i = 0; i < 9; ++i) {
      char c = upper ? (char)(r1[i] - 32) : r1[i];
      out[n++] = (kb_key_t){(int16_t)(31 + i * 47), ROW1_Y, 42, KEY_H, KEY_CHAR, c, NULL};
    }
    out[n++] = (kb_key_t){8, ROW2_Y, 58, KEY_H, KEY_SHIFT, 0, NULL};
    for (int i = 0; i < 7; ++i) {
      char c = upper ? (char)(r2[i] - 32) : r2[i];
      out[n++] = (kb_key_t){(int16_t)(78 + i * 47), ROW2_Y, 42, KEY_H, KEY_CHAR, c, NULL};
    }
    out[n++] = (kb_key_t){414, ROW2_Y, 58, KEY_H, KEY_BKSP, '\b', NULL};
    out[n++] = (kb_key_t){8, ROW3_Y, 106, KEY_H, KEY_PAGE_123, 0, "123"};
  } else if (page == 1) {
    static const char r0[] = "1234567890";
    static const char r1[] = "-/:;()$&@\"";
    static const char r2[] = ".,?!'";
    for (int i = 0; i < 10; ++i) {
      out[n++] = (kb_key_t){(int16_t)(8 + i * 47), ROW0_Y, 42, KEY_H, KEY_CHAR, r0[i], NULL};
    }
    for (int i = 0; i < 10; ++i) {
      out[n++] = (kb_key_t){(int16_t)(8 + i * 47), ROW1_Y, 42, KEY_H, KEY_CHAR, r1[i], NULL};
    }
    out[n++] = (kb_key_t){8, ROW2_Y, 58, KEY_H, KEY_PAGE_SYM, 0, "#+="};
    for (int i = 0; i < 5; ++i) {
      out[n++] = (kb_key_t){(int16_t)(78 + i * 66), ROW2_Y, 60, KEY_H, KEY_CHAR, r2[i], NULL};
    }
    out[n++] = (kb_key_t){414, ROW2_Y, 58, KEY_H, KEY_BKSP, '\b', NULL};
    out[n++] = (kb_key_t){8, ROW3_Y, 106, KEY_H, KEY_PAGE_123, 0, "ABC"};
  } else {
    static const char r0[] = "[]{}#%^*+=";
    static const char r1[] = "_\\|~<>`^$*";
    static const char r2[] = ".,?!'";
    for (int i = 0; i < 10; ++i) {
      out[n++] = (kb_key_t){(int16_t)(8 + i * 47), ROW0_Y, 42, KEY_H, KEY_CHAR, r0[i], NULL};
    }
    for (int i = 0; i < 10; ++i) {
      out[n++] = (kb_key_t){(int16_t)(8 + i * 47), ROW1_Y, 42, KEY_H, KEY_CHAR, r1[i], NULL};
    }
    out[n++] = (kb_key_t){8, ROW2_Y, 58, KEY_H, KEY_PAGE_SYM, 0, "123"};
    for (int i = 0; i < 5; ++i) {
      out[n++] = (kb_key_t){(int16_t)(78 + i * 66), ROW2_Y, 60, KEY_H, KEY_CHAR, r2[i], NULL};
    }
    out[n++] = (kb_key_t){414, ROW2_Y, 58, KEY_H, KEY_BKSP, '\b', NULL};
    out[n++] = (kb_key_t){8, ROW3_Y, 106, KEY_H, KEY_PAGE_123, 0, "ABC"};
  }
  out[n++] = (kb_key_t){122, ROW3_Y, 236, KEY_H, KEY_SPACE, ' ', "space"};
  const char *label = s_kb.cbs.return_label ? s_kb.cbs.return_label() : "send";
  out[n++] = (kb_key_t){366, ROW3_Y, 106, KEY_H, KEY_RETURN, '\r', label};
  return n;
}

static void prv_draw_keycap(const native_fb_t *fb, const kb_key_t *k, bool pressed, bool shift_on,
                            bool caps_lock, bool highlight_return) {
  bool is_mod = (k->kind != KEY_CHAR && k->kind != KEY_SPACE);
  bool inverted = pressed || (k->kind == KEY_SHIFT && (shift_on || caps_lock)) ||
                  (k->kind == KEY_RETURN && highlight_return);
  bool fg_white = inverted;

  /* Solid jet-black drop lip under each keycap */
  prv_draw_round_rect(fb, k->x, k->y + (is_mod ? 3 : 2), k->w, k->h, KEY_R, false);
  if (inverted) {
    prv_draw_round_rect(fb, k->x, k->y, k->w, k->h, KEY_R, false);
  } else {
    prv_draw_round_rect_border(fb, k->x, k->y, k->w, k->h, KEY_R, 2, true, false);
  }

  int cx = k->x + k->w / 2;
  int cy = k->y + k->h / 2;
  if (k->kind == KEY_CHAR) {
    prv_draw_centered_char(fb, &ios_x4_font_key, k->ch, cx, cy, fg_white, true, false);
  } else if (k->kind == KEY_SHIFT) {
    prv_draw_shift_icon(fb, cx, cy, shift_on || caps_lock, caps_lock, fg_white);
  } else if (k->kind == KEY_BKSP) {
    prv_draw_bksp_icon(fb, cx, cy, inverted);
  } else if (k->label) {
    prv_draw_centered_label(fb, &ios_x4_font_mod, k->label, cx, cy, fg_white, k->x + 2,
                            k->x + k->w - 2);
  }
}

static void prv_draw_ios_popup(const native_fb_t *fb, const kb_key_t *k, char glyph) {
#ifdef CONFIG_PLATFORM_XTEINKX4PRO
  // Keep feedback inside the key so the next scan needn't erase a popup over the draft.
  prv_draw_round_rect_border(fb, k->x + 3, k->y + 3, k->w - 6, k->h - 6, KEY_R - 2, 3, true, false);
  prv_draw_centered_char(fb, &ios_x4_font_key, glyph, k->x + k->w / 2, k->y + k->h / 2, false, true,
                         false);
  return;
#endif
  const int head_w = k->w + 28;
  const int head_h = 66;
  const int neck_h = 14;
  const int head_r = 13;

  int k_l = k->x;
  int k_r = k->x + k->w - 1;
  int k_bot = k->y + k->h - 1;

  int head_l = k->x + (k->w - head_w) / 2;
  if (head_l < 4)
    head_l = 4;
  if (head_l + head_w > KB_FB_W - 4)
    head_l = KB_FB_W - 4 - head_w;
  int head_r_x = head_l + head_w - 1;

  int head_top = k->y - head_h - neck_h + 6;
  if (head_top < 4)
    head_top = 4;
  int head_bot = head_top + head_h - 1;
  int neck_span = (k->y + 10) - head_bot;
  if (neck_span < 1)
    neck_span = 1;

  /* 1) Crisp jet-black drop shadow (+2, +2) */
  for (int y = head_top; y <= k_bot; ++y) {
    int lx, rx;
    if (y <= head_bot) {
      int dy = y - head_top;
      int inset = 0;
      if (dy < head_r)
        inset = prv_corner_inset(head_r, dy);
      else if (head_bot - y < 5)
        inset = prv_corner_inset(5, head_bot - y);
      lx = head_l + inset;
      rx = head_r_x - inset;
    } else if (y < k->y + 10) {
      int t = ((y - head_bot) * 256) / neck_span;
      int s = (t * t * (768 - 2 * t)) >> 16; /* smoothstep 0..256 */
      lx = head_l + (((k_l - head_l) * s + 128) >> 8);
      rx = head_r_x + (((k_r - head_r_x) * s + 128) >> 8);
    } else {
      int dy_bot = k_bot - y;
      int inset = (dy_bot < KEY_R) ? prv_corner_inset(KEY_R, dy_bot) : 0;
      lx = k_l + inset;
      rx = k_r - inset;
    }
    prv_fill_hline(fb, lx + 2, rx + 2, y + 2, false);
  }

  /* 2) Pure white teardrop fill + continuous 2px jet-black outline */
  int prev_lx = -1, prev_rx = -1;
  for (int y = head_top; y <= k_bot; ++y) {
    int lx, rx;
    if (y <= head_bot) {
      int dy = y - head_top;
      int inset = 0;
      if (dy < head_r)
        inset = prv_corner_inset(head_r, dy);
      else if (head_bot - y < 5)
        inset = prv_corner_inset(5, head_bot - y);
      lx = head_l + inset;
      rx = head_r_x - inset;
    } else if (y < k->y + 10) {
      int t = ((y - head_bot) * 256) / neck_span;
      int s = (t * t * (768 - 2 * t)) >> 16;
      lx = head_l + (((k_l - head_l) * s + 128) >> 8);
      rx = head_r_x + (((k_r - head_r_x) * s + 128) >> 8);
    } else {
      int dy_bot = k_bot - y;
      int inset = (dy_bot < KEY_R) ? prv_corner_inset(KEY_R, dy_bot) : 0;
      lx = k_l + inset;
      rx = k_r - inset;
    }
    if (y <= head_top + 1 || y >= k_bot - 1) {
      prv_fill_hline(fb, lx, rx, y, false);
    } else {
      prv_fill_hline(fb, lx, rx, y, true);
      int l_lo = (prev_lx >= 0 && prev_lx < lx) ? prev_lx : lx;
      int l_hi = (prev_lx >= 0 && prev_lx > lx) ? prev_lx : lx;
      int r_lo = (prev_rx >= 0 && prev_rx < rx) ? prev_rx : rx;
      int r_hi = (prev_rx >= 0 && prev_rx > rx) ? prev_rx : rx;
      prv_fill_hline(fb, l_lo, l_hi + 1, y, false);
      prv_fill_hline(fb, r_lo - 1, r_hi, y, false);
    }
    prev_lx = lx;
    prev_rx = rx;
  }

  int gcx = (head_l + head_r_x) / 2;
  int gcy = (head_top + head_bot) / 2 + 1;
  prv_draw_centered_char(fb, &ios_x4_font_pop, glyph, gcx, gcy, false, false, true);
}

/* --- Draft & Autocorrect Engine --- */

static size_t prv_draft_len(void) {
  return s_kb.draft ? strlen(s_kb.draft) : 0;
}

static size_t prv_word_start(void) {
  size_t i = prv_draft_len();
  while (i > 0) {
    char c = s_kb.draft[i - 1];
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '\'') {
      --i;
    } else {
      break;
    }
  }
  return i;
}

static void prv_extract_prev_word(size_t ws, char out[20]) {
  out[0] = '\0';
  if (!s_kb.draft)
    return;
  size_t end = ws;
  while (end > 0 && s_kb.draft[end - 1] == ' ')
    --end;
  if (end == 0)
    return;
  size_t start = end;
  while (start > 0) {
    char c = s_kb.draft[start - 1];
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '\'') {
      --start;
    } else {
      break;
    }
  }
  size_t len = end - start;
  if (len == 0)
    return;
  if (len > 18)
    len = 18;
  memcpy(out, s_kb.draft + start, len);
  out[len] = '\0';
}

static void prv_refresh_autocorrect(void) {
  if (!s_kb.draft)
    return;
  size_t len = strlen(s_kb.draft);
  size_t ws = prv_word_start();
  int wlen = (int)(len - ws);
  if (wlen <= 0) {
    s_kb.word_xy_len = 0;
  } else if (s_kb.word_xy_len > wlen) {
    s_kb.word_xy_len = wlen;
  }
  char prev[20];
  prv_extract_prev_word(ws, prev);
  const int16_t *txp = (s_kb.word_xy_len == wlen && wlen > 0 && wlen <= 15) ? s_kb.word_tx : NULL;
  const int16_t *typ = txp ? s_kb.word_ly : NULL;
  const uint8_t *hxp = txp ? s_kb.word_has_xy : NULL;
  ios_ac_suggest_spatial(s_kb.draft + ws, wlen, txp, typ, hxp, prev, &s_kb.ac);
  ios_ac_next_letter_bonus(s_kb.draft + ws, wlen, s_kb.next_bonus);
  if (s_kb.cbs.search) {
    s_kb.ac.auto_apply = false;
    memset(s_kb.next_bonus, 0, sizeof(s_kb.next_bonus));
  }
}

static void prv_notify_dirty(void) {
  if (s_kb.cbs.on_dirty)
    s_kb.cbs.on_dirty();
}

static void prv_finish_typing(void *unused) {
  s_kb.settle_timer = NULL;
  if (s_kb.open) {
    prv_set_fast(false);
    prv_notify_dirty();
  }
}

// Animate key feedback while typing. One settled frame restores text quality on pause.
static void prv_begin_typing(void) {
  if (s_kb.settle_timer && app_timer_reschedule(s_kb.settle_timer, TYPING_SETTLE_MS))
    return;
  s_kb.settle_timer = app_timer_register(TYPING_SETTLE_MS, prv_finish_typing, NULL);
  prv_set_fast(s_kb.settle_timer != NULL);
}

int x4_ios_kb_extra_height(void) {
  return s_kb.extra_h;
}

static void prv_wrap_input(void) {
  KeyboardState *kb = &s_kb;
  if (kb->cbs.reply || kb->cbs.search) {
    x4_reply_layout(&kb->layout, kb->draft);
    // Avoid moving the notification and controls on the first two line wraps.
    const int rows = kb->cbs.reply && kb->layout.count < 3 ? 3 : kb->layout.count;
    kb->extra_h = rows > 1 ? (rows - 1) * x4_reply_line_height(&kb->layout) : 0;
  }
}

static void prv_notify_draft_changed(size_t first_change) {
  prv_wrap_input();
  prv_begin_typing();
  if (s_kb.cbs.on_draft_changed)
    s_kb.cbs.on_draft_changed(first_change);
}

static void prv_replace_current_word(const char *replacement, char trailing, bool record_undo) {
  if (!s_kb.draft || s_kb.draft_cap < 2)
    return;
  size_t len = strlen(s_kb.draft);
  size_t ws = prv_word_start();
  size_t old_len = len - ws;
  size_t rep_len = strlen(replacement);
  size_t add_delim = trailing ? 1U : 0U;

  if (ws + rep_len + add_delim >= s_kb.draft_cap) {
    return;
  }

  if (record_undo && old_len > 0 && old_len < sizeof(s_kb.undo_raw)) {
    memcpy(s_kb.undo_raw, s_kb.draft + ws, old_len);
    s_kb.undo_raw[old_len] = '\0';
    s_kb.undo_pos = ws;
    s_kb.undo_new_len = rep_len + add_delim;
    s_kb.undo_valid = true;
  } else {
    s_kb.undo_valid = false;
  }

  memcpy(s_kb.draft + ws, replacement, rep_len);
  len = ws + rep_len;
  if (trailing) {
    s_kb.draft[len++] = trailing;
  }
  s_kb.draft[len] = '\0';
  s_kb.word_xy_len = 0;
  prv_refresh_autocorrect();
  prv_notify_draft_changed(ws);
}

static bool prv_is_boundary_punct(char ch) {
  return ch == ' ' || ch == '.' || ch == ',' || ch == '!' || ch == '?' || ch == ';' || ch == ':';
}

static void prv_append_char_at(char ch, int16_t tx, int16_t eff_ly, bool has_xy) {
  if (!s_kb.draft || s_kb.draft_cap < 2)
    return;
  size_t len = strlen(s_kb.draft);
  if (!len && ch == '\b')
    return;

  if (s_kb.editing) {
    // The Chat editor owns the UTF-8 cursor and preserves text after it.
    prv_begin_typing();
    if (s_kb.cbs.on_edit)
      s_kb.cbs.on_edit(ch);
    return;
  }

  if (ch == '\b') {
    /* iOS backspace-undo immediately after autocorrect */
    if (s_kb.undo_valid && len == s_kb.undo_pos + s_kb.undo_new_len) {
      size_t raw_len = strlen(s_kb.undo_raw);
      if (s_kb.undo_pos + raw_len < s_kb.draft_cap) {
        memcpy(s_kb.draft + s_kb.undo_pos, s_kb.undo_raw, raw_len);
        s_kb.draft[s_kb.undo_pos + raw_len] = '\0';
      }
      s_kb.undo_valid = false;
      s_kb.word_xy_len = 0;
      prv_refresh_autocorrect();
      prv_notify_draft_changed(s_kb.undo_pos);
      return;
    }
    s_kb.undo_valid = false;
    if (len > 0) {
      /* Delete one UTF-8 character safely */
      do {
        --len;
      } while (len > 0 && ((unsigned char)s_kb.draft[len] & 0xC0U) == 0x80U);
      s_kb.draft[len] = '\0';
      if (s_kb.word_xy_len > 0)
        s_kb.word_xy_len--;
    }
    if (len == 0)
      s_kb.shift_once = true;
    prv_refresh_autocorrect();
    prv_notify_draft_changed(len);
    return;
  }

  if (prv_is_boundary_punct(ch)) {
    /* Double-space -> ". " shortcut */
    if (!s_kb.cbs.search && ch == ' ' && len >= 2 && len + 1 < s_kb.draft_cap &&
        s_kb.draft[len - 1] == ' ' && s_kb.draft[len - 2] != ' ' && s_kb.draft[len - 2] != '.') {
      s_kb.draft[len - 1] = '.';
      s_kb.draft[len++] = ' ';
      s_kb.draft[len] = '\0';
      s_kb.undo_valid = false;
      s_kb.word_xy_len = 0;
      s_kb.shift_once = true;
      prv_refresh_autocorrect();
      prv_notify_draft_changed(len - 2);
      return;
    }
    if (s_kb.ac.has_word && s_kb.ac.auto_apply && s_kb.ac.best[0]) {
      prv_replace_current_word(s_kb.ac.best, ch, true);
      if (ch == '.' || ch == '!' || ch == '?')
        s_kb.shift_once = true;
      return;
    }
  }

  s_kb.undo_valid = false;
  if (ch >= 32 && ch <= 126 && len + 1 < s_kb.draft_cap) {
    s_kb.draft[len++] = ch;
    s_kb.draft[len] = '\0';

    bool is_word_ch = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '\'';
    if (is_word_ch) {
      size_t ws = prv_word_start();
      int wlen = (int)(len - ws);
      if (wlen == 1)
        s_kb.word_xy_len = 0;
      if (wlen <= 15 && s_kb.word_xy_len == wlen - 1) {
        s_kb.word_tx[s_kb.word_xy_len] = tx;
        s_kb.word_ly[s_kb.word_xy_len] = eff_ly;
        s_kb.word_has_xy[s_kb.word_xy_len] = has_xy ? 1U : 0U;
        s_kb.word_xy_len++;
      } else {
        s_kb.word_xy_len = 0;
      }
    } else {
      s_kb.word_xy_len = 0;
    }

    if (ch == ' ' && len >= 2) {
      char prev = s_kb.draft[len - 2];
      if (prev == '.' || prev == '!' || prev == '?')
        s_kb.shift_once = true;
    }
    prv_refresh_autocorrect();
    prv_notify_draft_changed(len - 1);
  }
}

static void prv_cancel_timer(AppTimer **timer) {
  if (*timer) {
    app_timer_cancel(*timer);
    *timer = NULL;
  }
}

static void prv_popup_timer_cb(void *ctx) {
  (void)ctx;
  s_kb.popup_timer = NULL;
  s_kb.popup_active = false;
  prv_notify_dirty();
}

static void prv_bksp_timer_cb(void *ctx) {
  (void)ctx;
  s_kb.bksp_timer = NULL;
  if (!s_kb.open || !s_kb.down_active || s_kb.down_area != HIT_KEY ||
      s_kb.pressed_kind != KEY_BKSP) {
    return;
  }
  size_t before = prv_draft_len();
  prv_append_char_at('\b', 0, 0, false);
  if (before != prv_draft_len()) {
    prv_notify_dirty();
    if (prv_draft_len() > 0)
      s_kb.bksp_timer = app_timer_register(BKSP_REPEAT_MS, prv_bksp_timer_cb, NULL);
  }
}

/* --- Forgiving iPhone Spatial Hit-Testing --- */

static int prv_hit_test_key(const kb_key_t *keys, unsigned nkeys, int x, int ly,
                            bool dynamic_bias) {
  if (ly < TRAY_Y0 - 4)
    return -1;
  int eff_y = ly + TOUCH_Y_BIAS;
  if (eff_y < ROW0_Y)
    eff_y = ROW0_Y;

  int best = -1;
  int best_score = 100000000;
  for (unsigned i = 0; i < nkeys; ++i) {
    const kb_key_t *k = &keys[i];
    int rx = x < k->x ? (k->x - x) : (x >= k->x + k->w ? (x - (k->x + k->w - 1)) : 0);
    int ry =
        eff_y < k->y ? (k->y - eff_y) : (eff_y >= k->y + k->h ? (eff_y - (k->y + k->h - 1)) : 0);
    int cx = k->x + k->w / 2;
    int cy = k->y + k->h / 2;
    int dcx = x - cx;
    int dcy = eff_y - cy;
    int score = (rx * rx + ry * ry * 2) * 16 + (dcx * dcx + dcy * dcy);

    if (dynamic_bias && k->kind == KEY_CHAR) {
      char lo = (k->ch >= 'A' && k->ch <= 'Z') ? (char)(k->ch + 32) : k->ch;
      if (lo >= 'a' && lo <= 'z') {
        score -= (int)s_kb.next_bonus[lo - 'a'] * 26;
      }
    }
    if (score < best_score) {
      best_score = score;
      best = (int)i;
    }
  }
  return best;
}

static void prv_resolve_native_xy(const TouchEvent *event, int16_t *out_x, int16_t *out_y) {
#ifndef CONFIG_FRAMEBUFFER_SCALE2
  *out_x = event->x;
  *out_y = event->y;
#else
  int16_t nx = (int16_t)(event->x * 2);
  int16_t ny = (int16_t)(event->y * 2);
#ifdef CONFIG_TOUCH
  if (pbl_device_is_ready(&TOUCH->dev)) {
    struct pbl_touch_sample sample;
    pbl_touch_get_last(TOUCH, &sample);
    if (sample.x / 2 == event->x && sample.y / 2 == event->y) {
      nx = (int16_t)sample.x;
      ny = (int16_t)sample.y;
    }
  }
#endif
  *out_x = nx;
  *out_y = ny;
#endif
}

static void prv_apply_quicktype_slot(int slot) {
  if (!s_kb.draft || ((s_kb.cbs.reply || s_kb.cbs.search) && prv_draft_len() + 1 >= s_kb.draft_cap))
    return;
  if (s_kb.editing) {
    if (slot != 1 && s_kb.cbs.on_jump)
      s_kb.cbs.on_jump(slot == 2);
    return;
  }
  if (s_kb.ac.has_word && s_kb.ac.raw[0]) {
    if (slot == 0) {
      prv_replace_current_word(s_kb.ac.raw, ' ', false);
    } else if (slot == 1 && s_kb.ac.best[0]) {
      prv_replace_current_word(s_kb.ac.best, ' ', true);
    } else if (slot == 2 && s_kb.ac.alt[0]) {
      prv_replace_current_word(s_kb.ac.alt, ' ', true);
    }
    return;
  }
  char prev[20];
  char n0[24] = {0}, n1[24] = {0}, n2[24] = {0};
  prv_extract_prev_word(prv_draft_len(), prev);
  ios_ac_predict_next(prev, n0, n1, n2);
  const char *pick = (slot == 0) ? n0 : (slot == 1 ? n1 : n2);
  if (pick[0]) {
    prv_replace_current_word(pick, ' ', false);
    s_kb.shift_once = false;
  }
}

/* --- Public Entry Points --- */

void x4_ios_kb_open(char *draft_buf, size_t draft_cap, const char *mode_label,
                    const char *placeholder, const X4IosKbCallbacks *cbs) {
  prv_cancel_timer(&s_kb.popup_timer);
  prv_cancel_timer(&s_kb.bksp_timer);
  if (s_kb.settle_timer) {
    prv_cancel_timer(&s_kb.settle_timer);
    prv_set_fast(false);
  }
  memset(&s_kb, 0, sizeof(s_kb));
  s_kb.open = true;
  s_kb.draft = draft_buf;
  s_kb.draft_cap = draft_cap;
  s_kb.pressed_idx = -1;
  if (cbs)
    s_kb.cbs = *cbs;
  snprintf(s_kb.mode_label, sizeof(s_kb.mode_label), "%s", mode_label ? mode_label : "Message");
  snprintf(s_kb.placeholder, sizeof(s_kb.placeholder), "%s", placeholder ? placeholder : "Message");
  s_kb.shift_once = (prv_draft_len() == 0);
  prv_refresh_autocorrect();
  prv_wrap_input();
}

void x4_ios_kb_close(void) {
  prv_cancel_timer(&s_kb.popup_timer);
  prv_cancel_timer(&s_kb.bksp_timer);
  prv_cancel_timer(&s_kb.settle_timer);
  s_kb.open = false;
  s_kb.draft = NULL;
  s_kb.down_active = false;
  s_kb.down_committed = false;
  s_kb.popup_active = false;
  prv_set_fast(false);
}

void x4_ios_kb_set_mode(const char *mode_label, const char *placeholder) {
  if (!s_kb.open)
    return;
  snprintf(s_kb.mode_label, sizeof(s_kb.mode_label), "%s", mode_label ? mode_label : "Message");
  snprintf(s_kb.placeholder, sizeof(s_kb.placeholder), "%s", placeholder ? placeholder : "Message");
}

void x4_ios_kb_set_view(unsigned lines, bool editing) {
  if (!s_kb.open)
    return;
  s_kb.extra_h = lines > 1 && lines <= 3 ? (int)(lines - 1) * X4_KB_LINE_H : 0;
  if (s_kb.editing == editing)
    return;
  s_kb.editing = editing;
  s_kb.undo_valid = false;
  s_kb.word_xy_len = 0;
  if (editing) {
    memset(s_kb.next_bonus, 0, sizeof(s_kb.next_bonus));
    s_kb.shift_once = false;
  } else {
    prv_refresh_autocorrect();
  }
}

void x4_ios_kb_sync_draft(void) {
  if (!s_kb.open)
    return;
  s_kb.word_xy_len = 0;
  s_kb.undo_valid = false;
  s_kb.editing = false;
  s_kb.extra_h = 0;
  prv_wrap_input();
  if (prv_draft_len() == 0) {
    s_kb.shift_once = true;
    prv_cancel_timer(&s_kb.popup_timer);
    s_kb.popup_active = false;
  }
  prv_refresh_autocorrect();
}

void x4_ios_kb_prepare_send(void) {
  if (!s_kb.open || !s_kb.draft || s_kb.editing)
    return;
  if (s_kb.ac.has_word && s_kb.ac.auto_apply && s_kb.ac.best[0]) {
    prv_replace_current_word(s_kb.ac.best, 0, false);
  }
}

void x4_ios_kb_draw(GContext *ctx, bool dark) {
  if (!s_kb.open || !ctx)
    return;

  GBitmap *cap = graphics_capture_frame_buffer(ctx);
  if (!cap)
    return;
  GBitmap stored = gbitmap_is_scaled2(cap) ? gbitmap_scaled2_get_stored(cap) : *cap;
  native_fb_t fb = {
    .words = (uint32_t *)stored.addr,
    .words_per_row = (int)(stored.row_size_bytes / 4U),
    .full_h = stored.bounds.size.h,
    .extra_h = s_kb.extra_h,
  };

  /* Pure white background across bottom 480x400 half + crisp top divider */
  const int top = -s_kb.extra_h;
  prv_fill_rect(&fb, 0, top, KB_FB_W, KB_FB_H - top, true);
  prv_fill_rect(&fb, 0, top, KB_FB_W, 2, false);

  /* 1) Slim mode header + Hide pill (ly = 3..22) */
  int mbase = top + 13 - ios_x4_font_mod.cap_top / 2;
  prv_draw_text_line(&fb, &ios_x4_font_mod, s_kb.mode_label, 14, mbase, false, false, 12, 380);
  bool hide_inv = (s_kb.down_active && s_kb.down_area == HIT_HIDE);
  const bool cancel = s_kb.cbs.reply || s_kb.cbs.search;
  const int left = cancel ? 390 : 404;
  prv_draw_round_rect_border(&fb, left, top + 3, 468 - left, 19, 5, 1, !hide_inv, false);
  prv_draw_centered_label(&fb, &ios_x4_font_mod, cancel ? "Cancel" : "Hide", (left + 468) / 2,
                          top + 12, hide_inv, left + 2, 466);

  /* 2) Rounded iMessage composer input pill + Send arrow (ly = 25..73) */
  size_t len = prv_draft_len();
  bool has_text = (len > 0);
  if (cancel) {
    char count[24];
    snprintf(count, sizeof(count), "%u / %u", (unsigned)len, (unsigned)(s_kb.draft_cap - 1));
    prv_draw_centered_label(&fb, &ios_x4_font_mod, count, 240, top + 12, false, 150, 330);
  } else if (len < s_kb.draft_cap && s_kb.draft_cap - len <= 40) {
    char remaining[24];
    snprintf(remaining, sizeof(remaining), "%u bytes left", (unsigned)(s_kb.draft_cap - len - 1));
    prv_draw_centered_label(&fb, &ios_x4_font_mod, remaining, 291, top + 12, false, 186, 395);
  }
  prv_draw_round_rect_border(&fb, PILL_X, top + PILL_Y, PILL_W, PILL_H - top, PILL_R, 2, true,
                             false);
  const int text_clip_l = X4_KB_TEXT_X;
  const int text_clip_r = SEND_CX - SEND_R - 10;
  const int text_baseline = PILL_Y + PILL_H / 2 - ios_x4_font_text.cap_top / 2;

  if (!has_text) {
    if (!cancel) {
      prv_draw_text_line(&fb, &ios_x4_font_text, s_kb.placeholder, text_clip_l, text_baseline,
                         false, true, text_clip_l, text_clip_r);
    }
    prv_fill_rect(&fb, text_clip_l, top + PILL_Y + 9, 3, 30, false);
  } else if (s_kb.cbs.search || s_kb.cbs.reply) {
    const X4ReplyLayout *layout = &s_kb.layout;
    const char *draft = s_kb.draft;
    const int line_height = x4_reply_line_height(layout);
    unsigned start = 0;
    int caret = text_clip_l;
    for (unsigned row = 0; row < layout->count; ++row) {
      const int baseline =
          top + PILL_Y + PILL_H / 2 - layout->font->cap_top / 2 + row * line_height;
      caret = text_clip_l;
      while (start < layout->end[row]) {
        const char ch = draft[start++];
        prv_draw_glyph_clipped(&fb, layout->font, ch, caret, baseline, false, false, text_clip_l,
                               text_clip_r);
        caret += x4_reply_advance(layout->font, ch);
      }
    }
    prv_fill_rect(&fb, caret, top + (layout->count - 1) * line_height + PILL_Y + 9, 3, 30, false);
  }
  // Chat draws non-empty drafts with the system font, including emoji.

  bool send_filled = has_text || (s_kb.down_active && s_kb.down_area == HIT_SEND_BTN);
  if (send_filled) {
    prv_draw_circle(&fb, SEND_CX, SEND_CY, SEND_R, false);
    prv_draw_send_arrow(&fb, SEND_CX, SEND_CY, true);
  } else {
    prv_draw_circle(&fb, SEND_CX, SEND_CY, SEND_R, false);
    prv_draw_circle(&fb, SEND_CX, SEND_CY, SEND_R - 2, true);
    prv_draw_send_arrow(&fb, SEND_CX, SEND_CY, false);
  }

  /* 3) 3-slot iOS QuickType autocorrect / suggestion strip (ly = 77..111) */
  prv_fill_rect(&fb, 0, QT_Y0 - 2, KB_FB_W, 2, false);
  prv_fill_rect(&fb, QT_SLOT_W, QT_Y0 + 5, 2, QT_H - 10, false);
  prv_fill_rect(&fb, QT_SLOT_W * 2, QT_Y0 + 5, 2, QT_H - 10, false);
  prv_fill_rect(&fb, 0, TRAY_Y0 - 2, KB_FB_W, 2, false);

  char slot0[28] = {0};
  char next0[24] = {0}, next1[24] = {0}, next2[24] = {0};
  const char *slot1 = "";
  const char *slot2 = "";
  bool highlight_center = false;
  if (cancel && len + 1 >= s_kb.draft_cap) {
    slot1 = "Limit reached";
  } else if (s_kb.editing) {
    snprintf(slot0, sizeof(slot0), "Start");
    slot1 = "Editing";
    slot2 = "End";
  } else if (s_kb.ac.has_word && s_kb.ac.raw[0]) {
    snprintf(slot0, sizeof(slot0), "\"%s\"", s_kb.ac.raw);
    slot1 = s_kb.ac.best[0] ? s_kb.ac.best : s_kb.ac.raw;
    slot2 = s_kb.ac.alt;
    highlight_center = s_kb.ac.auto_apply;
  } else {
    char prev[20];
    prv_extract_prev_word(len, prev);
    ios_ac_predict_next(prev, next0, next1, next2);
    snprintf(slot0, sizeof(slot0), "%s", next0);
    slot1 = next1;
    slot2 = next2;
  }

  const char *slots[3] = {slot0, slot1, slot2};
  int qcy = QT_Y0 + QT_H / 2;
  for (int i = 0; i < 3; ++i) {
    bool inv =
        (i == 1 && highlight_center) || (s_kb.down_active && !s_kb.down_committed &&
                                         s_kb.down_area == HIT_QT_SLOT && s_kb.down_slot == i);
    if (inv && slots[i][0]) {
      prv_draw_round_rect(&fb, i * QT_SLOT_W + 6, QT_Y0 + 2, QT_SLOT_W - 10, QT_H - 6, 7, false);
    }
    if (slots[i][0]) {
      prv_draw_centered_label(&fb, &ios_x4_font_mod, slots[i], i * QT_SLOT_W + QT_SLOT_W / 2, qcy,
                              inv, i * QT_SLOT_W + 6, (i + 1) * QT_SLOT_W - 6);
    }
  }

  /* 4) 4-row iPhone Light keycaps */
  bool upper = (s_kb.page == 0) && (s_kb.shift_once || s_kb.caps_lock);
  kb_key_t keys[36];
  unsigned nkeys = prv_build_page_keys(s_kb.page, upper, keys);
  for (unsigned i = 0; i < nkeys; ++i) {
    bool pressed = s_kb.down_active && s_kb.down_area == HIT_KEY &&
                   s_kb.pressed_page == s_kb.page && (int)i == s_kb.pressed_idx &&
                   keys[i].kind != KEY_CHAR;
    prv_draw_keycap(&fb, &keys[i], pressed, upper, s_kb.caps_lock, has_text);
  }

  /* 5) Enlarged iPhone teardrop callout popup on character press */
  if (s_kb.popup_active && s_kb.popup_page == s_kb.page && s_kb.popup_key_idx < nkeys) {
    prv_draw_ios_popup(&fb, &keys[s_kb.popup_key_idx], s_kb.popup_glyph);
  }

  if (dark) {
    int y_end = KB_BOT_Y0 + KB_FB_H;
    if (y_end > fb.full_h)
      y_end = fb.full_h;
    int nw = KB_FB_W / 32;
    if (nw > fb.words_per_row)
      nw = fb.words_per_row;
    for (int py = KB_BOT_Y0 + top; py < y_end; ++py) {
      uint32_t *row = fb.words + py * fb.words_per_row;
      for (int w = 0; w < nw; ++w) {
        row[w] ^= 0xFFFFFFFFu;
      }
    }
  }

  graphics_release_frame_buffer(ctx, cap);
}

static bool prv_commit_down(void) {
  if (!s_kb.down_active || s_kb.down_committed) {
    return false;
  }
  hit_area_t area = s_kb.down_area;
  kb_key_kind_t kind = s_kb.pressed_kind;
  char ch = s_kb.pressed_ch;
  uint8_t page = s_kb.pressed_page;
  int16_t tx = s_kb.down_tx;
  int16_t eff_ly = s_kb.down_eff_ly;
  s_kb.down_committed = true;

  if (area == HIT_HIDE) {
    if (s_kb.cbs.on_close)
      s_kb.cbs.on_close();
    return true;
  }
  if (area == HIT_SEND_BTN) {
    x4_ios_kb_prepare_send();
    if (s_kb.cbs.on_send)
      s_kb.cbs.on_send();
    return true;
  }
  if (area == HIT_KEY) {
    switch (kind) {
      case KEY_CHAR:
        prv_append_char_at(ch, tx, eff_ly, page == 0);
        if (s_kb.shift_once && !s_kb.caps_lock) {
          s_kb.shift_once = false;
        }
        prv_cancel_timer(&s_kb.popup_timer);
        s_kb.popup_timer = app_timer_register(POPUP_DISMISS_MS, prv_popup_timer_cb, NULL);
        break;
      case KEY_SPACE:
        prv_append_char_at(' ', 0, 0, false);
        if (s_kb.page != 0)
          s_kb.page = 0;
        break;
      case KEY_RETURN:
        x4_ios_kb_prepare_send();
        if (s_kb.cbs.on_send)
          s_kb.cbs.on_send();
        return true;
      default:
        break;
    }
  }
  return false;
}

bool x4_ios_kb_handle_touch(const TouchEvent *event) {
  if (!s_kb.open || !event)
    return false;

  int16_t raw_x, raw_y;
  prv_resolve_native_xy(event, &raw_x, &raw_y);
  int ly = (int)raw_y - KB_BOT_Y0;
#ifdef CONFIG_DISPLAY_T5
  if (ly >= TRAY_Y0) {
    int x = raw_x;
    t5_keyboard_adjust(&x, &ly);
    raw_x = x;
    if (ly < TRAY_Y0) ly = TRAY_Y0;
  }
#endif

  bool in_kb = (ly >= -s_kb.extra_h);
  if (!in_kb && !s_kb.down_active) {
    return false; /* Let Chat scroll/tap messages in the top half */
  }

  switch (event->type) {
    case TouchEvent_Touchdown: {
#ifdef CONFIG_DISPLAY_T5
      s_kb.candidate = -1;
#endif
      prv_cancel_timer(&s_kb.bksp_timer);
      /* Defensive rollover: commit any still-open press before hit-testing the new finger. */
      if (s_kb.down_active && !s_kb.down_committed) {
        if (prv_commit_down()) {
          s_kb.down_active = false;
          s_kb.down_area = HIT_NONE;
          s_kb.pressed_idx = -1;
          return true;
        }
      }

      s_kb.down_active = true;
      s_kb.down_committed = false;
      s_kb.down_area = HIT_NONE;
      s_kb.pressed_idx = -1;

      if (ly < PILL_Y - s_kb.extra_h && raw_x >= 390) {
        s_kb.down_area = HIT_HIDE;
        prv_notify_dirty();
        return true;
      }
      if (ly >= PILL_Y && ly < QT_Y0 - 2 && raw_x >= X4_KB_SEND_X) {
        s_kb.down_area = HIT_SEND_BTN;
        prv_notify_dirty();
        return true;
      }
      if (ly >= QT_Y0 - 2 && ly < TRAY_Y0) {
        s_kb.down_area = HIT_QT_SLOT;
        s_kb.down_slot = raw_x / QT_SLOT_W;
        if (s_kb.down_slot < 0)
          s_kb.down_slot = 0;
        if (s_kb.down_slot > 2)
          s_kb.down_slot = 2;
        prv_apply_quicktype_slot(s_kb.down_slot);
        s_kb.down_committed = true;
        prv_notify_dirty();
        return true;
      }

      bool upper = (s_kb.page == 0) && (s_kb.shift_once || s_kb.caps_lock);
      kb_key_t keys[36];
      unsigned nkeys = prv_build_page_keys(s_kb.page, upper, keys);
      int idx = prv_hit_test_key(keys, nkeys, raw_x, ly, s_kb.page == 0);
      if (idx >= 0) {
        const kb_key_t *k = &keys[idx];
        int eff_ly = ly + TOUCH_Y_BIAS;
        if (eff_ly < ROW0_Y)
          eff_ly = ROW0_Y;
        s_kb.down_area = HIT_KEY;
        s_kb.pressed_idx = idx;
        s_kb.pressed_kind = k->kind;
        s_kb.pressed_ch = k->ch;
        s_kb.pressed_page = s_kb.page;
        s_kb.down_raw_x = raw_x;
        s_kb.down_raw_y = raw_y;
        s_kb.down_tx = raw_x;
        s_kb.down_eff_ly = (int16_t)eff_ly;
        if (k->kind == KEY_CHAR) {
          prv_begin_typing();
          prv_cancel_timer(&s_kb.popup_timer);
          s_kb.popup_active = true;
          s_kb.popup_page = s_kb.page;
          s_kb.popup_key_idx = (uint8_t)idx;
          s_kb.popup_glyph = k->ch;
        } else if (k->kind == KEY_BKSP) {
          prv_append_char_at('\b', 0, 0, false);
          s_kb.down_committed = true;
          if (prv_draft_len() > 0)
            s_kb.bksp_timer = app_timer_register(BKSP_REPEAT_DELAY_MS, prv_bksp_timer_cb, NULL);
        } else if (k->kind == KEY_SHIFT) {
          uint64_t now_ms = pbl_uptime_ms();
          if (s_kb.caps_lock) {
            s_kb.caps_lock = false;
            s_kb.shift_once = false;
          } else if (s_kb.shift_once && now_ms - s_kb.last_shift_ms < DOUBLE_SHIFT_MS) {
            s_kb.caps_lock = true;
          } else {
            s_kb.shift_once = !s_kb.shift_once;
          }
          s_kb.last_shift_ms = now_ms;
          s_kb.down_committed = true;
        } else if (k->kind == KEY_PAGE_123) {
          s_kb.page = (s_kb.page == 0) ? 1 : 0;
          s_kb.caps_lock = false;
          s_kb.down_committed = true;
        } else if (k->kind == KEY_PAGE_SYM) {
          s_kb.page = (s_kb.page == 1) ? 2 : 1;
          s_kb.down_committed = true;
        }
        prv_notify_dirty();
      }
      return true;
    }

    case TouchEvent_PositionUpdate: {
      if (!s_kb.down_active || s_kb.down_committed || s_kb.down_area != HIT_KEY ||
          s_kb.pressed_kind != KEY_CHAR || s_kb.pressed_page != s_kb.page) {
        return true;
      }
      /* Ignore tiny thumb-pad wobble (< 15 px) so tap coordinates and dynamic bias stay intact. */
      int dx = (int)raw_x - (int)s_kb.down_raw_x;
      int dy = (int)raw_y - (int)s_kb.down_raw_y;
      if (dx * dx + dy * dy < TOUCH_DRAG_SQ) {
#ifdef CONFIG_DISPLAY_T5
        s_kb.candidate = -1;
#endif
        return true;
      }
      bool upper = (s_kb.page == 0) && (s_kb.shift_once || s_kb.caps_lock);
      kb_key_t keys[36];
      unsigned nkeys = prv_build_page_keys(s_kb.page, upper, keys);
      int idx = prv_hit_test_key(keys, nkeys, raw_x, ly, false);
#ifdef CONFIG_DISPLAY_T5
      // Ignore the tail of a rolling thumb. A slide must settle on its destination.
      if (s_kb.candidate != idx) {
        s_kb.candidate = idx;
        s_kb.candidate_since = event->sample_ticks;
        return true;
      }
      if ((uint16_t)(event->sample_ticks - s_kb.candidate_since) * 1000u <
          18u * CONFIG_KERNEL_TICK_HZ) return true;
#endif
      if (idx >= 0 && keys[idx].kind == KEY_CHAR && idx != s_kb.pressed_idx) {
        int eff_ly = ly + TOUCH_Y_BIAS;
        if (eff_ly < ROW0_Y)
          eff_ly = ROW0_Y;
        s_kb.pressed_idx = idx;
        s_kb.pressed_ch = keys[idx].ch;
        s_kb.down_raw_x = raw_x;
        s_kb.down_raw_y = raw_y;
        s_kb.down_tx = raw_x;
        s_kb.down_eff_ly = (int16_t)eff_ly;
        s_kb.popup_active = true;
        s_kb.popup_page = s_kb.page;
        s_kb.popup_key_idx = (uint8_t)idx;
        s_kb.popup_glyph = keys[idx].ch;
        prv_notify_dirty();
      }
      return true;
    }

    case TouchEvent_Liftoff: {
      prv_cancel_timer(&s_kb.bksp_timer);
      if (!s_kb.down_active)
        return true;
      prv_commit_down();
      s_kb.down_active = false;
      s_kb.down_committed = false;
      s_kb.down_area = HIT_NONE;
      s_kb.pressed_idx = -1;
      if (s_kb.open) {
        prv_notify_dirty();
      }
      return true;
    }
  }
  return true;
}

#if defined(CONFIG_SOC_POSIX)
bool input_sdl_text_active(void) {
  return s_app_keyboard.open;
}

static void prv_host_char_cb(void *data) {
  uint8_t ch = (uint8_t)(uintptr_t)data;
  if (!s_kb.open)
    return;

  if (ch == 0x1b) {
    if (s_kb.cbs.on_close)
      s_kb.cbs.on_close();
    return;
  }
  if (ch == '\r') {
    x4_ios_kb_prepare_send();
    if (s_kb.cbs.on_send)
      s_kb.cbs.on_send();
    return;
  }
  if (ch == '\b') {
    prv_append_char_at('\b', 0, 0, false);
    prv_notify_dirty();
    return;
  }
  if (ch == ' ') {
    prv_append_char_at(' ', 0, 0, false);
    if (s_kb.page != 0)
      s_kb.page = 0;
    prv_notify_dirty();
    return;
  }
  if (ch >= 0x20 && ch <= 0x7e) {
    char c = (char)ch;
    bool is_alpha = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    if (is_alpha) {
      int idx = (c >= 'A' && c <= 'Z') ? (c - 'A') : (c - 'a');
      bool upper = (c >= 'A' && c <= 'Z') || s_kb.shift_once || s_kb.caps_lock;
      char out_ch = upper ? (char)('A' + idx) : (char)('a' + idx);
      s_kb.page = 0;
      kb_key_t keys[36];
      unsigned nkeys = prv_build_page_keys(0, upper, keys);
      for (unsigned i = 0; i < nkeys; ++i) {
        if (keys[i].kind == KEY_CHAR && keys[i].ch == out_ch) {
          s_kb.popup_active = true;
          s_kb.popup_page = 0;
          s_kb.popup_key_idx = (uint8_t)i;
          s_kb.popup_glyph = out_ch;
          prv_cancel_timer(&s_kb.popup_timer);
          s_kb.popup_timer = app_timer_register(POPUP_DISMISS_MS, prv_popup_timer_cb, NULL);
          break;
        }
      }
      prv_append_char_at(out_ch, (int16_t)k_key_cx[idx], (int16_t)k_key_cy[idx], true);
      if (s_kb.shift_once && !s_kb.caps_lock) {
        s_kb.shift_once = false;
      }
    } else {
      prv_append_char_at(c, 0, 0, false);
    }
    prv_notify_dirty();
  }
}

void input_sdl_on_text_char(uint8_t ch) {
  if (!s_app_keyboard.open)
    return;
  process_manager_send_callback_event_to_process(PebbleTask_App, prv_host_char_cb,
                                                 (void *)(uintptr_t)ch);
}
#endif /* CONFIG_SOC_POSIX */

#endif /* CHAT_X4_NATIVE_KB */
