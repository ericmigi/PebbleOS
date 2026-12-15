/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "test_recognizer_impl.h"

#include <pbl/kernel/time.h>

#include <applib/ui/recognizer/pan.h>
#include <applib/ui/recognizer/recognizer_impl.h>
#include <applib/ui/recognizer/recognizer_private.h>
#include <clar.h>
#include <fake_rtc.h>

void recognizer_manager_handle_state_change(RecognizerManager *manager, Recognizer *changed) {
}

static void prv_event_cb(const Recognizer *recognizer, RecognizerEvent event) {
}

static void prv_dispatch(Recognizer *r, TouchEventType type, int16_t y, uint64_t ticks) {
  const TouchEvent e = {.type = type, .y = y, .sample_ticks = (uint16_t)ticks};
  recognizer_handle_touch_event(r, &e);
}

// The entire batch is delivered at a single app tick, after the sample counter wraps.
static GPoint prv_release(uint32_t hold_ms) {
  fake_rtc_init(0, 0);
  fake_rtc_increment_ticks(65536 + PBL_TICK_HZ);
  NEW_RECOGNIZER(r) = pan_recognizer_create(prv_event_cb, nullptr, PanAxis_Vertical);
  const uint32_t step = PBL_TICK_HZ / 50;
  prv_dispatch(r, TouchEvent_Touchdown, 200, 65536 - step);
  prv_dispatch(r, TouchEvent_PositionUpdate, 160, 65536);
  prv_dispatch(r, TouchEvent_PositionUpdate, 120, 65536 + step);
  prv_dispatch(r, TouchEvent_Liftoff, 0, 65536 + step + hold_ms * PBL_TICK_HZ / 1000);
  return pan_recognizer_get_velocity(r);
}

void test_reader_pan__queued_flick_keeps_velocity(void) {
  const GPoint v = prv_release(10);
  cl_assert(v.y <= -2000 && v.y > -2200);
}

void test_reader_pan__pause_before_release_stops_motion(void) {
  cl_assert_equal_i(prv_release(150).y, 0);
}
