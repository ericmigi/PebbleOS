/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <errno.h>
#include <string.h>

#include <pbl/devicetree.h>
#include <pbl/drivers/charger.h>
#include <pbl/drivers/gpio.h>
#include <pbl/drivers/i2c.h>
#include <pbl/kernel/delay.h>
#include <pbl/kernel/mmio.h>
#include <pbl/util/misc.h>
#include <pbl/util/size.h>

// X4 Pro board wiring: charge STAT plus the S3's native USB frame counter.
#define USB_FRAME_NUMBER 0x60038024U

struct x4pro_charger {
  struct pbl_charger charger;
  struct pbl_i2c_dev gauge;
  struct pbl_gpio stat;
};

static const struct x4pro_charger *prv_dev(const struct pbl_charger *charger) {
  return PBL_CONTAINER_OF(charger, const struct x4pro_charger, charger);
}

static int prv_init(const struct pbl_charger *charger) {
  return pbl_gpio_configure(&prv_dev(charger)->stat, PBL_GPIO_INPUT);
}

static int prv_online(const struct pbl_charger *charger, bool *online) {
  int stat = pbl_gpio_get(&prv_dev(charger)->stat);
  if (stat < 0) {
    return stat;
  }
  *online = stat != 0;
  if (!*online) {
    uint32_t frame = pbl_readl(USB_FRAME_NUMBER);
    pbl_sleep_ms(3);
    *online = frame != pbl_readl(USB_FRAME_NUMBER);
  }
  return 0;
}

static int prv_status(const struct pbl_charger *charger, enum pbl_charger_status *status) {
  int stat = pbl_gpio_get(&prv_dev(charger)->stat);
  if (stat < 0) {
    return stat;
  }
  *status = stat ? PBL_CHARGER_STATUS_CONSTANT_CURRENT : PBL_CHARGER_STATUS_UNKNOWN;
  return 0;
}

#define REG_VERSION   0x00U
#define REG_SOC       0x04U
#define REG_MODE      0x08U
#define REG_SOC_ALERT 0x0bU
#define REG_BATINFO   0x10U
#define MODE_NORMAL   0x00U
#define MODE_RESTART  0x30U
#define MODE_DEFAULT  0xf0U
#define UPDATE_FLAG   0x80U

// The reader's cell, as its stock firmware loads it. The gauge reports 0% without it.
static const uint8_t s_batinfo[80] = {
  0x50, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xaa, 0xbf, 0xb5, 0xb4, 0xa4, 0x9c, 0xeb, 0xe2,
  0xdf, 0xe5, 0xca, 0xa0, 0x8a, 0x62, 0x53, 0x48, 0x40, 0x3a, 0x32, 0xb1, 0xae, 0xda, 0xb5, 0xff,
  0xff, 0xff, 0xe8, 0xdb, 0xd9, 0xd6, 0xd4, 0xd2, 0xd0, 0xcb, 0xc3, 0xbc, 0x9e, 0x87, 0x7b, 0x71,
  0x72, 0x7c, 0x8c, 0xa3, 0xb7, 0xc8, 0xa5, 0x4f, 0x00, 0x00, 0xab, 0x02, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x64, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x23,
};

static bool prv_running(uint8_t version) {
  return (version & 0xfdU) == 0x0dU;
}

// Restart the gauge and wait for its first state of charge.
static int prv_restart(const struct pbl_i2c_dev *gauge) {
  static const uint8_t modes[] = {MODE_DEFAULT, MODE_RESTART, MODE_NORMAL};
  for (size_t i = 0; i < PBL_ARRAY_SIZE(modes); i++) {
    int ret = pbl_i2c_reg_write_byte(gauge, REG_MODE, modes[i]);
    if (ret != 0) {
      return ret;
    }
    pbl_sleep_ms(20);
  }
  uint8_t value = 0;
  bool running = false;
  for (unsigned i = 0; i < 50U && !running; i++) {
    running = pbl_i2c_reg_read_byte(gauge, REG_VERSION, &value) == 0 && prv_running(value);
    if (!running) {
      pbl_sleep_ms(20);
    }
  }
  for (unsigned i = 0; running && i < 30U; i++) {
    if (pbl_i2c_reg_read_byte(gauge, REG_SOC, &value) == 0 && value <= 100U) {
      return 0;
    }
    pbl_sleep_ms(100);
  }
  return -EAGAIN;
}

// A gauge awake, with the cell's profile in it. An I2C error leaves it for the next try
// rather than rewriting part of a profile.
static int prv_ensure_profile(const struct pbl_i2c_dev *gauge) {
  uint8_t mode, version, alert;
  uint8_t stored[sizeof(s_batinfo)];
  int ret = pbl_i2c_reg_read_byte(gauge, REG_MODE, &mode);
  if (ret == 0) {
    ret = pbl_i2c_reg_read_byte(gauge, REG_VERSION, &version);
  }
  if (ret == 0) {
    ret = pbl_i2c_reg_read_byte(gauge, REG_SOC_ALERT, &alert);
  }
  if (ret == 0) {
    ret = pbl_i2c_burst_read(gauge, REG_BATINFO, stored, sizeof(stored));
  }
  if (ret != 0) {
    return ret;
  }
  bool restart = mode != MODE_NORMAL || !prv_running(version);
  if (!(alert & UPDATE_FLAG) || memcmp(stored, s_batinfo, sizeof(stored)) != 0) {
    for (size_t i = 0; i < sizeof(s_batinfo); i++) {
      ret = pbl_i2c_reg_write_byte(gauge, (uint8_t)(REG_BATINFO + i), s_batinfo[i]);
      if (ret != 0) {
        return ret;
      }
    }
    ret = pbl_i2c_reg_write_byte(gauge, REG_SOC_ALERT, UPDATE_FLAG);
    if (ret != 0) {
      return ret;
    }
    pbl_sleep_ms(20);
    restart = true;
  }
  return restart ? prv_restart(gauge) : 0;
}

static int prv_read(const struct pbl_charger *charger, struct pbl_charger_measurements *meas) {
  // Tried again on every reading until it succeeds: the bus is shared with the touch panel
  static bool s_profiled;
  if (!s_profiled) {
    s_profiled = prv_ensure_profile(&prv_dev(charger)->gauge) == 0;
  }
  // Read VERSION through SOC_ALERT in one snapshot. A gauge that still reports no
  // state of charge falls back to the voltage curve.
  uint8_t data[12];
  int ret = pbl_i2c_burst_read(&prv_dev(charger)->gauge, 0, data, sizeof(data));
  if (ret != 0) {
    return ret;
  }
  if ((data[0] & 0xfd) != 0x0d || data[8] != 0) {
    return -EAGAIN;
  }
  meas->voltage_mv = ((((data[2] & 0x3f) << 8 | data[3]) * 5) + 8) >> 4;
  meas->soc_percent = (data[11] & 0x80) && data[4] <= 100 ? data[4] : -1;
  meas->temp_mc = (int)data[6] * 500 - 40000;
  meas->current_ua = 0;
  meas->current_unavailable = true;
  return 0;
}

static int prv_enable(const struct pbl_charger *charger, bool enable) {
  return enable ? 0 : -ENOTSUP;
}

static const struct pbl_charger_ops s_ops = {
  .init = prv_init,
  .is_online = prv_online,
  .get_status = prv_status,
  .get_measurements = prv_read,
  .enable = prv_enable,
};

#define X4PRO_CHARGER_DEFINE(sym, bus, addr, pin)                               \
  PBL_CHARGER_STATE_DEFINE(sym);                                                \
  PBL_DEVICE_INSTANCE(sym, struct x4pro_charger, struct pbl_charger, charger) { \
    .charger = PBL_CHARGER_INIT(sym, "cw2017", &(bus)->dev, &s_ops),            \
    .gauge = PBL_I2C_DEV(bus, addr), .stat = pin,                               \
  }

#include PBL_DT_INSTANCES(xteink_x4_pro_charger)
