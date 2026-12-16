/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <errno.h>

#include <pbl/drivers/charger/picco.h>
#include <pbl/drivers/i2c.h>
#include <pbl/shell/shell.h>
#include <pbl/util/bits.h>

#include <devicetree/devices.h>

// Picco's SGM41562 reports external power and charge phase, not cell voltage.
static const struct pbl_i2c_dev s_charger = PBL_I2C_DEV(&dt_i2c_periph, 0x03);

// Some Picco revisions use an AW32001 with the same status bit layout.
static const struct pbl_i2c_dev s_aw32001 = PBL_I2C_DEV(&dt_i2c_periph, 0x49);

#define REG_STATUS   0x08U
#define POWER_GOOD   PBL_BIT(1)
#define CHARGE_PHASE PBL_GENMASK(4, 3)

// Probe the alternate part by ID before interpreting its status. Never program the charger.
static int prv_snapshot(uint8_t *status, const char **name) {
  if (!pbl_device_is_ready(&s_charger.bus->dev))
    return -ENODEV;
  int ret = pbl_i2c_reg_read_byte(&s_charger, REG_STATUS, status);
  if (ret != -ENXIO) {
    *name = "SGM41562";
    return ret;
  }
  uint8_t id;
  ret = pbl_i2c_reg_read_byte(&s_aw32001, 0x0a, &id);
  if (ret)
    return ret;
  if (id != 0x49)
    return -ENODEV;
  *name = "AW32001";
  return pbl_i2c_reg_read_byte(&s_aw32001, REG_STATUS, status);
}

static int prv_online(const struct pbl_charger *charger, bool *online) {
  uint8_t status;
  const char *name;
  int ret = prv_snapshot(&status, &name);
  if (!ret)
    *online = (status & POWER_GOOD) != 0;
  return ret;
}

static int prv_status(const struct pbl_charger *charger, enum pbl_charger_status *result) {
  static const enum pbl_charger_status phases[] = {
    PBL_CHARGER_STATUS_UNKNOWN, PBL_CHARGER_STATUS_TRICKLE, PBL_CHARGER_STATUS_CONSTANT_CURRENT,
    PBL_CHARGER_STATUS_FULL
  };
  uint8_t status;
  const char *name;
  int ret = prv_snapshot(&status, &name);
  if (ret)
    return ret;
  *result = status & POWER_GOOD ? phases[PBL_FIELD_GET(CHARGE_PHASE, status)]
                                : PBL_CHARGER_STATUS_UNKNOWN;
  return 0;
}

// Picco stock firmware 2912 voltage anchors via FreeInk BatteryMonitor, 100% to 0%.
static int prv_percent(int mv, bool charging) {
  static const uint16_t plugged[] = {4305, 4305, 4300, 4290, 4235, 4187, 4124,
                                     4078, 4045, 4013, 3984, 3961, 3941, 3923,
                                     3906, 3894, 3876, 3840, 3805, 3760, 3500};
  static const uint16_t unplugged[] = {4305, 4229, 4171, 4118, 4065, 4019, 3955,
                                       3915, 3876, 3841, 3812, 3786, 3764, 3745,
                                       3730, 3717, 3697, 3667, 3636, 3565, 3300};
  const uint16_t *curve = charging ? plugged : unplugged;
  if (mv >= curve[0])
    return 100;
  for (int i = 1; i <= 20; ++i) {
    if (mv < curve[i])
      continue;
    // The two highest charging anchors coincide. Interpolate the entire 10% span.
    int span = curve[i - 1] == curve[0] ? 5 * i : 5;
    return 100 - 5 * i + span * (mv - curve[i]) / (curve[i - 1] - curve[i]);
  }
  return 0;
}

static int prv_read(const struct pbl_charger *charger, struct pbl_charger_measurements *meas) {
  enum pbl_charger_status status;
  int ret = prv_status(charger, &status);
  if (ret)
    return ret;
  ret = picco_read_battery_mv(&meas->voltage_mv);
  if (ret)
    return ret;
  bool charging =
      status == PBL_CHARGER_STATUS_TRICKLE || status == PBL_CHARGER_STATUS_CONSTANT_CURRENT;
  meas->soc_percent = prv_percent(meas->voltage_mv, charging);
  meas->current_unavailable = true;
  meas->current_ua = 0;
  meas->temp_mc = 25000; // No battery temperature sensor.
  return 0;
}

static int prv_enable(const struct pbl_charger *charger, bool enable) {
  return enable ? 0 : -ENOTSUP;
}

static const struct pbl_charger_ops s_ops = {
  .is_online = prv_online,
  .get_status = prv_status,
  .get_measurements = prv_read,
  .enable = prv_enable,
};

PBL_CHARGER_STATE_DEFINE(pbl_charger_picco);
const struct pbl_charger pbl_charger_picco =
    PBL_CHARGER_INIT(pbl_charger_picco, "picco", &dt_i2c_periph.dev, &s_ops);
PBL_DEVICE_REGISTER(pbl_charger_picco, &pbl_charger_picco.dev);

#ifdef CONFIG_SHELL
static int prv_status_cmd(const struct pbl_shell *sh, size_t argc, char **argv) {
  static const char *const phases[] = {"idle", "pre-charge", "fast-charge", "complete"};
  uint8_t status;
  const char *name;
  int ret = prv_snapshot(&status, &name);
  if (ret) {
    pbl_shell_error(sh, "Picco charger unavailable (%d)", ret);
    return ret;
  }
  bool online = (status & POWER_GOOD) != 0U;
  pbl_shell_print(sh, "%s 0x%02x, external power %s, charge phase %s", name, (unsigned)status,
                  online ? "present" : "absent",
                  online ? phases[PBL_FIELD_GET(CHARGE_PHASE, status)] : "inactive");
  return 0;
}
PBL_SHELL_CMD_REGISTER(sgm41562, nullptr, "Read Picco external power and charge phase",
                       prv_status_cmd);
#endif
