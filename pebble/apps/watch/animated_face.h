/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <pbl/kernel/time.h>

#include <applib/app_focus_service.h>
#include <applib/app_timer.h>
#include <applib/ui/window.h>
#include <process_state/app_state/app_state.h>

// First member of each animated face's app state.
typedef struct {
  Window window;
  AppTimer *timer;
  bool paused;
} AnimatedFace;

static void prv_face_frame(void *context) {
  AnimatedFace *face = context;
  face->timer = nullptr;
  if (!face->paused) {
    layer_mark_dirty(&face->window.layer);
  }
}

static void animated_face_schedule(AnimatedFace *face, uint32_t delay_ms) {
  if (!face->paused && !face->timer) {
    face->timer = app_timer_register(delay_ms, prv_face_frame, face);
  }
}

static inline void animated_face_schedule_at(AnimatedFace *face, uint64_t deadline) {
  const uint64_t now = pbl_uptime_ms();
  animated_face_schedule(face, deadline > now ? (uint32_t)(deadline - now) : 1U);
}

static void animated_face_focus(bool focused) {
  AnimatedFace *face = app_state_get_user_data();
  face->paused = !focused;
  if (focused) {
    layer_mark_dirty(&face->window.layer);
  } else if (face->timer) {
    app_timer_cancel(face->timer);
    face->timer = nullptr;
  }
}
