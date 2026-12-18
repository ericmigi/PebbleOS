/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#ifndef CONFIG_MFG

#include <pbl/input/input.h>
#include <pbl/kernel/reboot.h>
#include <pbl/kernel/work.h>

#include <kernel/event_loop.h>

#ifdef CONFIG_READER_THREE_BUTTON
#include <pbl/kernel/time.h>

#include <shell/prefs.h>

#define SELECT_MIN_MS 600U
#define SELECT_MAX_MS 1400U
static uint32_t s_pressed_ms;
#endif

// Held this long, a board's power key powers off
#define POWER_KEY_HOLD_MS 2000U

static void prv_power_off(void *data) {
  pbl_power_off();
}

// On KernelMain, as the Shut Down menu does: the prepare handlers wait on the system queues
static void prv_held(struct pbl_work *work) {
  launcher_task_add_callback(prv_power_off, nullptr);
}

static PBL_DELAYED_WORK_DEFINE(s_hold, prv_held);

static void prv_input_cb(const struct pbl_input_event *evt, void *user_data) {
  if (evt->type != PBL_INPUT_EV_KEY || evt->code != PBL_INPUT_KEY_POWER) {
    return;
  }

  if (evt->value) {
#ifdef CONFIG_READER_THREE_BUTTON
    s_pressed_ms = pbl_uptime_ms();
#endif
    (void)pbl_delayed_work_reschedule(&pbl_sys_workq, &s_hold, PBL_MSEC(POWER_KEY_HOLD_MS));
  } else {
#if defined(CONFIG_BOARD_BOOX_PICCO) || defined(CONFIG_READER_THREE_BUTTON)
    uint16_t key = PBL_INPUT_KEY_BACK;
#ifdef CONFIG_READER_THREE_BUTTON
    // Picco has no dedicated Select. Keep a gap before shutdown so an early
    // release while powering off cannot activate the highlighted item.
    const uint32_t held_ms = (uint32_t)pbl_uptime_ms() - s_pressed_ms;
    if (held_ms >= POWER_KEY_HOLD_MS) {
      return;
    }
    if (held_ms >= SELECT_MIN_MS &&
        (!touch_is_globally_enabled() || !touch_navigation_menu_is_enabled())) {
      if (held_ms >= SELECT_MAX_MS) {
        (void)pbl_delayed_work_cancel(&s_hold);
        return;
      }
      key = PBL_INPUT_KEY_SELECT;
    }
#endif
    // A release after shutdown has fired must not also navigate back.
    if (pbl_delayed_work_cancel(&s_hold)) {
      pbl_input_report_key(key, true, true);
      pbl_input_report_key(key, false, true);
    }
#else
    (void)pbl_delayed_work_cancel(&s_hold);
#endif
  }
}

PBL_INPUT_CALLBACK_DEFINE(prv_input_cb, nullptr);

#endif
