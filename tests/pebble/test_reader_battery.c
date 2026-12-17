/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <pbl/drivers/charger.h>
#include <pbl/services/battery/battery_monitor.h>
#include <pbl/util/ratio.h>

#include <clar.h>
#include <fake_rtc.h>
#include <fake_sys_work.h>
#include <fake_work.h>
#include <kernel/events.h>

const struct pbl_charger *const CHARGER = nullptr;
static int s_soc;
static bool s_usb;
static bool s_charging;
static bool s_low_power;
static bool s_standby;
static PreciseBatteryChargeState s_state;
static CallbackEventCallback s_callback;

void launcher_task_add_callback(CallbackEventCallback callback, void *data) {
  cl_assert(data == nullptr);
  s_callback = callback;
}

static void prv_expire(void) {
  s_callback = nullptr;
  fake_work_fire(battery_monitor_get_standby_timer());
  cl_assert(s_callback != nullptr);
  cl_assert(!s_standby);
}

int pbl_charger_get_measurements(const struct pbl_charger *charger,
                                 struct pbl_charger_measurements *meas) {
  meas->voltage_mv = 3800;
  meas->soc_percent = s_soc;
  return 0;
}

bool battery_is_usb_connected(void) {
  return s_usb;
}

bool battery_charge_controller_thinks_we_are_charging(void) {
  return s_charging;
}

void low_power_enter(void) {
  s_low_power = true;
}

void low_power_exit(void) {
  s_low_power = false;
}

bool low_power_is_active(void) {
  return s_low_power;
}

void low_power_standby(void) {
  s_standby = true;
}

void pbl_power_off(void) {
  cl_fail("unexpected shutdown");
  abort();
}

bool firmware_update_is_in_progress(void) {
  return false;
}

void event_put(PebbleEvent *event) {
  cl_assert_equal_i(event->type, PEBBLE_BATTERY_STATE_CHANGE_EVENT);
  s_state = event->battery_state.new_state;
  battery_monitor_handle_state_change_event(s_state);
}

static void prv_sample(int percent) {
  s_soc = percent;
  battery_state_force_update();
  fake_work_fire(battery_state_get_periodic_timer());
  fake_sys_work_callbacks_invoke_pending();
}

void test_reader_battery__initialize(void) {
  fake_rtc_init(0, 0);
  fake_rtc_auto_increment_ticks(0);
  s_usb = s_charging = s_low_power = s_standby = false;
  s_soc = 50;
  battery_monitor_init();
  // Home can draw while the first timer callback is still queued.
  cl_assert_equal_i(battery_get_charge_state().charge_percent, 50);
  prv_sample(50);
}

void test_reader_battery__cleanup(void) {
  fake_sys_work_callbacks_cleanup();
  fake_work_cleanup();
}

void test_reader_battery__gauge_resolution_and_charge_phase(void) {
  prv_sample(67);
  cl_assert_equal_i(battery_get_charge_state().charge_percent, 67);
  s_usb = true;
  prv_sample(67);
  cl_assert(battery_get_charge_state().is_plugged);
  cl_assert(!battery_get_charge_state().is_charging);
  s_charging = true;
  prv_sample(68);
  cl_assert(battery_get_charge_state().is_charging);
  prv_sample(100);
  cl_assert_equal_i(s_state.charge_percent, PBL_RATIO32_MAX);
  cl_assert_equal_i(battery_get_charge_state().charge_percent, 100);
  cl_assert(!battery_get_charge_state().is_charging);
}

void test_reader_battery__zero_enters_standby(void) {
  prv_sample(1);
  cl_assert(s_low_power);
  cl_assert(!battery_monitor_critical_lockout());
  prv_sample(0);
  cl_assert_equal_i(s_state.charge_percent, 0);
  cl_assert(battery_monitor_critical_lockout());
  prv_expire();
  s_callback(nullptr);
  cl_assert(s_standby);
}

void test_reader_battery__cable_inserted_between_samples_cancels_shutdown(void) {
  prv_sample(1);
  prv_sample(0);
  s_usb = true;
  prv_expire();
  s_callback(nullptr);
  cl_assert(!s_standby);
  fake_work_fire(battery_state_get_periodic_timer());
  fake_sys_work_callbacks_invoke_pending();
  cl_assert(!s_low_power);
  cl_assert(!battery_monitor_critical_lockout());
  cl_assert(!fake_work_is_scheduled(battery_monitor_get_standby_timer()));
}

void test_reader_battery__old_timeout_cannot_skip_a_new_countdown(void) {
  prv_sample(1);
  prv_sample(0);
  prv_expire();
  s_usb = true;
  prv_sample(0);
  s_usb = false;
  prv_sample(0);
  s_callback(nullptr);
  cl_assert(!s_standby);
  cl_assert(fake_work_is_scheduled(battery_monitor_get_standby_timer()));
}
