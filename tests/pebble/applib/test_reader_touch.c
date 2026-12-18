/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <applib/graphics/framebuffer.h>
#include <applib/touch_service_private.h>
#include <clar.h>
#include <kernel/events.h>
#include <kernel/pebble_tasks.h>

static TouchServiceState s_state;
static FrameBuffer s_fb;
static EventServiceInfo *s_events;
static int s_system, s_raw, s_controls;
static TouchEvent s_last, s_last_control;

FrameBuffer *app_state_get_framebuffer(void) {
  return &s_fb;
}

TouchServiceState *app_state_get_touch_service_state(void) {
  return &s_state;
}

TouchServiceState *kernel_applib_get_touch_service_state(void) {
  return &s_state;
}

PebbleTask pebble_task_get_current(void) {
  return PebbleTask_App;
}

bool sys_app_is_watchface(void) {
  return false;
}

void sys_touch_reset(void) {
}
void sys_touch_set_raw_subscribed(bool subscribed) {
}

void event_service_client_subscribe(EventServiceInfo *info) {
  cl_assert(!s_events);
  s_events = info;
}

void event_service_client_unsubscribe(EventServiceInfo *info) {
  cl_assert_equal_p(s_events, info);
  s_events = nullptr;
}

static void prv_receive(const TouchEvent *event, void *context) {
  ++*(int *)context;
  s_last = *event;
}

static void prv_controls(const TouchEvent *event, void *context) {
  cl_assert_equal_p(&s_state, context);
  s_last_control = *event;
  prv_receive(event, &s_controls);
}

static void prv_touch(TouchEventType type, int x, int y) {
  PebbleEvent e = {.type = PEBBLE_TOUCH_EVENT, .touch.event = {.type = type, .x = x, .y = y}};
  s_events->handler(&e, s_events->context);
}

void test_reader_touch__initialize(void) {
  s_fb.size = GSize(144, 168);
  s_events = nullptr;
  s_system = s_raw = s_controls = 0;
  touch_service_state_init(&s_state);
  touch_service_set_reader_controls(prv_controls);
  touch_service_set_system_handler(prv_receive, &s_system);
  touch_service_subscribe(prv_receive, &s_raw);
}

void test_reader_touch__margin_gesture_cannot_enter_app(void) {
  prv_touch(TouchEvent_Touchdown, 240, 728);
  cl_assert_equal_i(728, s_last.y);
  prv_touch(TouchEvent_Liftoff, 240, 400);
  cl_assert_equal_i(2, s_controls);
  cl_assert_equal_i(0, s_raw);
  cl_assert_equal_i(0, s_system);
}

void test_reader_touch__app_drag_stays_in_app_coordinates(void) {
  prv_touch(TouchEvent_Touchdown, 455, 651);
  cl_assert_equal_i(143, s_last.x);
  cl_assert_equal_i(167, s_last.y);
  prv_touch(TouchEvent_Liftoff, 23, 147);
  cl_assert_equal_i(-1, s_last.x);
  cl_assert_equal_i(-1, s_last.y);
  cl_assert_equal_i(0, s_controls);
  cl_assert_equal_i(2, s_raw);
  cl_assert_equal_i(2, s_system);
}

void test_reader_touch__two_times_menu_uses_logical_coordinates(void) {
  s_fb.size = GSize(240, 400);
  touch_service_unsubscribe();
  prv_touch(TouchEvent_Touchdown, 479, 799);
  cl_assert_equal_i(239, s_last.x);
  cl_assert_equal_i(399, s_last.y);
  cl_assert_equal_i(1, s_system);
}

void test_reader_touch__controls_keep_subscription_until_exit(void) {
  touch_service_set_system_handler(nullptr, nullptr);
  touch_service_unsubscribe();
  prv_touch(TouchEvent_Touchdown, 55, 74);
  cl_assert_equal_i(1, s_controls);
  touch_service_set_reader_controls(nullptr);
  cl_assert(!s_events);
}

bool sys_touch_service_is_enabled(void) {
  return true;
}

void app_touch_nav_set_participating(bool enable) {
}

void test_reader_touch__new_contact_cancels_missing_button_release(void) {
  prv_touch(TouchEvent_Touchdown, 92, 728);
  s_state.margin_button = BUTTON_ID_UP;
  // A new contact starts inside the app before the previous release arrives.
  prv_touch(TouchEvent_Touchdown, 240, 400);
  cl_assert_equal_i(2, s_controls);
  cl_assert_equal_i(TouchEvent_Liftoff, s_last_control.type);
  cl_assert(s_last_control.non_navigational);
  cl_assert_equal_i(1, s_system);
  cl_assert_equal_i(1, s_raw);
  cl_assert_equal_i(TouchEvent_Touchdown, s_last.type);
  cl_assert_equal_i(72, s_last.x);
  cl_assert_equal_i(84, s_last.y);
}
