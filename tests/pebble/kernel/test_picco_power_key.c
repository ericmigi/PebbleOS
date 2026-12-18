/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <stdlib.h>

#include <pbl/input/input.h>
#include <pbl/kernel/reboot.h>
#include <pbl/kernel/time.h>
#include <pbl/kernel/work.h>

#include <clar.h>
#include <kernel/event_loop.h>
#include <shell/prefs.h>

struct pbl_workq pbl_sys_workq;
static struct pbl_delayed_work *s_pending;
static uint64_t s_now;
static bool s_touch, s_navigation, s_shutdown;
static int s_events;
static uint16_t s_key;

uint64_t pbl_uptime_ms(void) {
  return s_now;
}

bool touch_is_globally_enabled(void) {
  return s_touch;
}

bool touch_navigation_menu_is_enabled(void) {
  return s_navigation;
}

bool pbl_delayed_work_reschedule(struct pbl_workq *q, struct pbl_delayed_work *work,
                                 pbl_timeout_t delay) {
  s_pending = work;
  return false;
}

bool pbl_delayed_work_cancel(struct pbl_delayed_work *work) {
  bool pending = s_pending == work;
  s_pending = nullptr;
  return pending;
}

void pbl_power_off(void) {
  abort();
}

void launcher_task_add_callback(CallbackEventCallback callback, void *data) {
  s_shutdown = true;
}

static void prv_record(const struct pbl_input_event *event, void *unused) {
  if (event->type == PBL_INPUT_EV_KEY && event->code != PBL_INPUT_KEY_POWER) {
    cl_assert_equal_i(s_events == 0, event->value);
    if (s_events == 0) {
      s_key = event->code;
    }
    cl_assert_equal_i(s_key, event->code);
    ++s_events;
  }
}

PBL_INPUT_CALLBACK_DEFINE(prv_record, nullptr);

void test_picco_power_key__initialize(void) {
  s_touch = s_navigation = true;
  s_shutdown = false;
  s_pending = nullptr;
  s_now = UINT32_MAX - 300;
}

static void prv_press(unsigned ms, uint16_t expected) {
  s_events = 0;
  pbl_input_report_key(PBL_INPUT_KEY_POWER, true, true);
  cl_assert(s_pending);
  s_now += ms;
  pbl_input_report_key(PBL_INPUT_KEY_POWER, false, true);
  cl_assert_equal_i(expected ? 2 : 0, s_events);
  if (expected) {
    cl_assert_equal_i(expected, s_key);
  }
}

void test_picco_power_key__touch_keeps_back(void) {
  prv_press(100, PBL_INPUT_KEY_BACK);
  prv_press(900, PBL_INPUT_KEY_BACK);
}

void test_picco_power_key__select_while_touch_disabled(void) {
  s_touch = false;
  prv_press(600, PBL_INPUT_KEY_SELECT);
  prv_press(599, PBL_INPUT_KEY_BACK);
  prv_press(1399, PBL_INPUT_KEY_SELECT);
  prv_press(1400, 0);
  cl_assert(!s_pending);
}

void test_picco_power_key__select_while_menu_gestures_disabled(void) {
  s_navigation = false;
  prv_press(800, PBL_INPUT_KEY_SELECT);
  prv_press(100, PBL_INPUT_KEY_BACK);
}

void test_picco_power_key__shutdown_survives_late_work(void) {
  s_touch = false;
  prv_press(2000, 0);
  cl_assert(s_pending);
  s_pending->work.fn(&s_pending->work);
  cl_assert(s_shutdown);
}
