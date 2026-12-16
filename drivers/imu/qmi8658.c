/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <errno.h>

#include <pbl/devicetree.h>
#include <pbl/drivers/accel.h>
#include <pbl/drivers/i2c.h>
#include <pbl/kernel/delay.h>
#include <pbl/kernel/time.h>
#include <pbl/util/bits.h>
#include <pbl/util/misc.h>

#define WHO_AM_I       0x00U
#define CHIP_ID        0x05U
#define CTRL1          0x02U
#define AUTO_INCREMENT PBL_BIT(6)
#define SENSOR_DISABLE PBL_BIT(0)
#define CTRL2          0x03U
#define ACCEL_2G_117HZ 0x06U
#define CTRL7          0x08U
#define ACCEL_ENABLE   PBL_BIT(0)
#define STATUS0        0x2eU
#define ACCEL_READY    PBL_BIT(0)
#define AX_L           0x35U

struct qmi8658 {
  struct pbl_accel accel;
  struct pbl_i2c_dev chip;
};

static const struct pbl_i2c_dev *prv_chip(const struct pbl_accel *accel) {
  return &PBL_CONTAINER_OF(accel, const struct qmi8658, accel)->chip;
}

static int prv_power_down(const struct pbl_i2c_dev *chip) {
  // Attempt both writes even on a partial setup or bus error.
  int ret;
  for (unsigned attempt = 0; attempt < 2; attempt++) {
    ret = pbl_i2c_reg_write_byte(chip, CTRL7, 0);
    int off = pbl_i2c_reg_write_byte(chip, CTRL1, AUTO_INCREMENT | SENSOR_DISABLE);
    if (ret == 0 && off == 0) {
      return 0;
    }
    if (ret == 0) {
      ret = off;
    }
  }
  return ret;
}

static int prv_init(const struct pbl_accel *accel) {
  const struct pbl_i2c_dev *chip = prv_chip(accel);
  uint8_t id;
  if (pbl_i2c_reg_read_byte(chip, WHO_AM_I, &id) != 0 || id != CHIP_ID) {
    return -ENODEV;
  }
  return prv_power_down(chip);
}

static int16_t prv_mg(const uint8_t *data) {
  int16_t raw = (int16_t)((uint16_t)data[1] << 8 | data[0]);
  return (int32_t)raw * 1000 / 16384;
}

static int prv_measure(const struct pbl_i2c_dev *chip, struct pbl_accel_sample *sample) {
  int ret = pbl_i2c_reg_write_byte(chip, CTRL1, AUTO_INCREMENT);
  if (ret != 0) {
    return ret;
  }
  ret = pbl_i2c_reg_write_byte(chip, CTRL2, ACCEL_2G_117HZ);
  if (ret != 0) {
    return ret;
  }
  ret = pbl_i2c_reg_write_byte(chip, CTRL7, ACCEL_ENABLE);
  if (ret != 0) {
    return ret;
  }

  // Allow the sensor to settle after power-down. The first ready sample can saturate.
  for (unsigned i = 0; i < 5; i++) {
    pbl_sleep_ms(i == 0 ? 60 : 10);
    uint8_t status;
    ret = pbl_i2c_reg_read_byte(chip, STATUS0, &status);
    if (ret != 0) {
      return ret;
    }
    if (status & ACCEL_READY) {
      uint8_t data[6];
      ret = pbl_i2c_burst_read(chip, AX_L, data, sizeof(data));
      if (ret != 0) {
        return ret;
      }
      *sample = (struct pbl_accel_sample){
        .timestamp_us = pbl_realtime_ms() * 1000ULL,
        .x = prv_mg(data),
        .y = prv_mg(data + 2),
        .z = prv_mg(data + 4),
      };
      return 0;
    }
  }
  return -ETIMEDOUT;
}

static int prv_peek(const struct pbl_accel *accel, struct pbl_accel_sample *sample) {
  const struct pbl_i2c_dev *chip = prv_chip(accel);
  int ret = prv_measure(chip, sample);
  int off = prv_power_down(chip);
  return ret != 0 ? ret : off;
}

// The service sets a sampling interval even with no subscribers. Only peek wakes the sensor.
static int prv_set_interval(const struct pbl_accel *accel, uint32_t interval, uint32_t *actual) {
  *actual = 0;
  return interval == 0 ? 0 : -ENOTSUP;
}

static int prv_set_samples(const struct pbl_accel *accel, uint32_t count) {
  return count == 0 ? 0 : -ENOTSUP;
}

static uint32_t prv_none(const struct pbl_accel *accel) {
  return 0;
}

static const struct pbl_accel_ops s_ops = {
  .init = prv_init,
  .peek = prv_peek,
  .get_sampling_interval = prv_none,
  .set_sampling_interval = prv_set_interval,
  .get_max_num_samples = prv_none,
  .set_num_samples = prv_set_samples,
};

#define QMI8658_DEFINE(sym, bus, addr)                                                            \
  PBL_ACCEL_STATE_DEFINE(sym);                                                                    \
  PBL_DEVICE_INSTANCE(sym, struct qmi8658, struct pbl_accel, accel) {                             \
    .accel = PBL_ACCEL_INIT(sym, "qmi8658", &(bus)->dev, &s_ops), .chip = PBL_I2C_DEV(bus, addr), \
  }
#include PBL_DT_INSTANCES(qst_qmi8658)
