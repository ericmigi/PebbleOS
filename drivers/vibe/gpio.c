/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <pbl/devicetree.h>
#include <pbl/drivers/vibe/gpio.h>
#include <pbl/util/misc.h>

static const struct pbl_vibe_gpio *prv_get(const struct pbl_vibe *vibe) {
  return PBL_CONTAINER_OF(vibe, const struct pbl_vibe_gpio, vibe);
}

static int prv_init(const struct pbl_vibe *vibe) {
  return pbl_gpio_configure(&prv_get(vibe)->gpio, PBL_GPIO_OUTPUT_INACTIVE);
}

// ponytail: binary on/off GPIO drive; add PWM if variable vibe intensity matters
static int prv_start(const struct pbl_vibe *vibe, int8_t strength) {
  return pbl_gpio_set(&prv_get(vibe)->gpio, strength != VIBE_STRENGTH_OFF);
}

static int prv_stop(const struct pbl_vibe *vibe) {
  return pbl_gpio_set(&prv_get(vibe)->gpio, false);
}

const struct pbl_vibe_ops pbl_vibe_gpio_ops = {
  .init = prv_init,
  .start = prv_start,
  .stop = prv_stop,
};

#include PBL_DT_INSTANCES(coredevices_gpio_vibe)
