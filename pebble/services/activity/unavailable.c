/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <pbl/kernel/syscall.h>
#include <pbl/services/activity/activity.h>
#include <pbl/services/activity/health_permission.h>

// Keep existing SDK calls available to apps on readers without activity tracking.
PBL_SYSCALL(bool, sys_activity_get_sessions, (INOUT_OPT, uint32_t *, session_entries),
            (VAL, ActivitySession *, sessions)) {
  return false;
}

PBL_SYSCALL(bool, sys_activity_is_initialized) {
  return false;
}

PBL_SYSCALL(bool, sys_activity_prefs_heart_rate_is_enabled) {
  return false;
}

PBL_SYSCALL(bool, sys_activity_get_minute_history, (VAL, HealthMinuteData *, minute_data),
            (INOUT, uint32_t *, num_records), (INOUT, time_t *, utc_start)) {
  return false;
}

PBL_SYSCALL(bool, sys_activity_get_step_averages, (VAL, enum pbl_weekday, day_of_week),
            (OUT_BUF, ActivityMetricAverages *, averages, sizeof(*averages))) {
  return false;
}

PBL_SYSCALL(bool, sys_activity_get_metric, (VAL, ActivityMetric, metric),
            (VAL, uint32_t, history_len), (VAL, int32_t *, history)) {
  return false;
}

PBL_SYSCALL(bool, sys_activity_sessions_is_session_type_ongoing, (VAL, ActivitySessionType, type)) {
  return false;
}

PBL_SYSCALL(bool, sys_activity_health_allowed) {
  return false;
}

bool health_permission_allowed(PebbleTask task) {
  return false;
}

void health_permission_handle_changed(const Uuid *uuid) {
}
