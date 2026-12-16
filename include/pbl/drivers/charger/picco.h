/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <pbl/drivers/charger.h>

extern const struct pbl_charger pbl_charger_picco;
#define PICCO_CHARGER (&pbl_charger_picco)

int picco_read_battery_mv(int32_t *mv);
