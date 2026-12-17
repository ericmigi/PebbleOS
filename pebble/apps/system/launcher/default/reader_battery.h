/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#ifdef CONFIG_READER_GREY
#include <applib/battery_state_service.h>

// Piggyback ordinary percentage changes on the next clock tick or menu redraw.
static inline bool reader_battery_needs_refresh(BatteryChargeState previous,
                                                BatteryChargeState current) {
  return current.is_charging != previous.is_charging || current.is_plugged != previous.is_plugged ||
         (current.charge_percent != previous.charge_percent &&
          (current.charge_percent <= CONFIG_BATTERY_WARNING_FIRST_PERCENT ||
           previous.charge_percent <= CONFIG_BATTERY_WARNING_FIRST_PERCENT));
}
#endif
