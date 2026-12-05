/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <pbl/drivers/gpio.h>
#include <pbl/drivers/vibe.h>

/** @cond INTERNAL_HIDDEN */
struct pbl_vibe_gpio {
  struct pbl_vibe vibe;
  struct pbl_gpio gpio;
};

extern const struct pbl_vibe_ops pbl_vibe_gpio_ops;

#define PBL_VIBE_GPIO_DEFINE(sym, _name, _gpio)                                        \
  PBL_VIBE_STATE_DEFINE(sym);                                                          \
  PBL_DEVICE_INSTANCE(sym, struct pbl_vibe_gpio, struct pbl_vibe, vibe) {              \
    .vibe = PBL_VIBE_INIT(sym, _name, nullptr, &pbl_vibe_gpio_ops, VIBE_STRENGTH_OFF), \
    .gpio = _gpio,                                                                     \
  }
/** @endcond */
