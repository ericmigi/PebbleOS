/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pbl/services/touch/touch_event.h>

#include <applib/graphics/gcontext.h>

#if defined(CONFIG_PLATFORM_TOUCH) && \
    (defined(CONFIG_FRAMEBUFFER_SCALE2) || defined(CONFIG_PLATFORM_XTEINKX4PRO))
#define CHAT_X4_NATIVE_KB 1
#else
#define CHAT_X4_NATIVE_KB 0
#endif

#if CHAT_X4_NATIVE_KB

#ifdef CONFIG_FRAMEBUFFER_SCALE2
/* Logical height occupied by the native 480x400 bottom-half keyboard (400 / 2 = 200 logical px). */
#define X4_IOS_KB_LOGICAL_H 200
#else
#define X4_IOS_KB_LOGICAL_H 400
#endif

// Physical dimensions shared with the wrapped text layer. Key centers stay fixed.
#define X4_REPLY_CAPACITY 161
#define X4_KB_LINE_H      36
#define X4_KB_TEXT_X      30
#define X4_KB_TEXT_W      378
#define X4_KB_FIELD_Y     25
#define X4_KB_FIELD_H     48
#define X4_KB_SEND_X      412

typedef struct {
  void (*on_dirty)(void);
  void (*on_send)(void);
  void (*on_close)(void);
  void (*on_draft_changed)(size_t first_change);
  void (*on_edit)(char ch);
  void (*on_jump)(bool end);
  const char *(*return_label)(void);
  bool search;
  bool reply;
  void *context;
} X4IosKbCallbacks;

void x4_ios_kb_open(char *draft_buf, size_t draft_cap, const char *mode_label,
                    const char *placeholder, const X4IosKbCallbacks *cbs);
void x4_ios_kb_close(void);
void *x4_ios_kb_context(void);
bool x4_ios_kb_is_open(void);
int x4_ios_kb_extra_height(void);
void x4_ios_kb_set_mode(const char *mode_label, const char *placeholder);
void x4_ios_kb_sync_draft(void);
void x4_ios_kb_set_view(unsigned lines, bool editing);
void x4_ios_kb_prepare_send(void);
void x4_ios_kb_draw(GContext *ctx, bool dark);
bool x4_ios_kb_handle_touch(const TouchEvent *event);

#endif /* CHAT_X4_NATIVE_KB */
