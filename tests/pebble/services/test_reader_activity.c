/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <pbl/services/activity/health_permission.h>

#include <clar.h>
#include <syscall/syscall.h>

void test_reader_activity__sdk_reports_health_unavailable(void) {
  cl_assert(!sys_activity_is_initialized());
  cl_assert(!sys_activity_health_allowed());
  cl_assert(!sys_activity_prefs_heart_rate_is_enabled());
  cl_assert(!sys_activity_sessions_is_session_type_ongoing(ActivitySessionType_Sleep));
  cl_assert(!health_permission_allowed(PebbleTask_App));
  cl_assert(!health_permission_allowed(PebbleTask_Worker));
}

void test_reader_activity__reads_fail_without_returning_synthetic_metrics(void) {
  int32_t steps = -1;
  cl_assert(!sys_activity_get_metric(ActivityMetricStepCount, 1, &steps));
  cl_assert_equal_i(steps, -1);
  ActivityMetricAverages averages;
  cl_assert(!sys_activity_get_step_averages(0, &averages));
  uint32_t count = 1;
  time_t start = 0;
  HealthMinuteData minute;
  cl_assert(!sys_activity_get_minute_history(&minute, &count, &start));
  ActivitySession session;
  cl_assert(!sys_activity_get_sessions(&count, &session));
}
