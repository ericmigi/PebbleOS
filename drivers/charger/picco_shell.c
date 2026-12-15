/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <errno.h>

#include <pbl/drivers/i2c.h>
#include <pbl/shell/shell.h>
#include <pbl/util/bits.h>

#include <devicetree/devices.h>

// Picco's SGM41562 reports external power and charge phase, not cell voltage.
static const struct pbl_i2c_dev s_charger = PBL_I2C_DEV(&dt_i2c_periph, 0x03);

#define REG_STATUS   0x08U
#define POWER_GOOD   PBL_BIT(1)
#define CHARGE_PHASE PBL_GENMASK(4, 3)

static int prv_status(const struct pbl_shell *sh, size_t argc, char **argv) {
  static const char *const phases[] = {"idle", "pre-charge", "fast-charge", "complete"};
  uint8_t status;
  if (!pbl_device_is_ready(&s_charger.bus->dev)) {
    pbl_shell_error(sh, "I2C bus unavailable");
    return -ENODEV;
  }

  // A single snapshot avoids mixing values across a cable transition.
  int ret = pbl_i2c_reg_read_byte(&s_charger, REG_STATUS, &status);
  if (ret != 0) {
    pbl_shell_error(sh, "SGM41562 status unavailable (%d)", ret);
    return ret;
  }
  bool online = (status & POWER_GOOD) != 0U;
  pbl_shell_print(sh, "SGM41562 0x%02x, external power %s, charge phase %s", (unsigned)status,
                  online ? "present" : "absent",
                  online ? phases[PBL_FIELD_GET(CHARGE_PHASE, status)] : "inactive");
  pbl_shell_print(sh, "Battery indicator simulated. Run picco_mv for diagnostic voltage.");
  return 0;
}

PBL_SHELL_CMD_REGISTER(sgm41562, nullptr, "Read Picco external power and charge phase", prv_status);
