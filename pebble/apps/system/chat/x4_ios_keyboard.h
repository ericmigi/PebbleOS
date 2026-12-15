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

typedef struct {
  void (*on_dirty)(void);
  void (*on_send)(void);
  void (*on_close)(void);
  void (*on_draft_changed)(void);
} X4IosKbCallbacks;

void x4_ios_kb_open(char *draft_buf, size_t draft_cap, const char *mode_label,
                    const char *placeholder, const X4IosKbCallbacks *cbs);
void x4_ios_kb_close(void);
void x4_ios_kb_set_mode(const char *mode_label, const char *placeholder);
void x4_ios_kb_sync_draft(void);
void x4_ios_kb_prepare_send(void);
void x4_ios_kb_draw(GContext *ctx, bool dark);
bool x4_ios_kb_handle_touch(const TouchEvent *event);

#endif /* CHAT_X4_NATIVE_KB */
