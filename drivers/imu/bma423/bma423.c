/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <errno.h>
#include <inttypes.h>

#include <pbl/devicetree.h>
#include <pbl/drivers/accel.h>
#include <pbl/drivers/gpio.h>
#include <pbl/drivers/i2c.h>
#include <pbl/drivers/imu/bma423/bma423.h>
#include <pbl/kernel/delay.h>
#include <pbl/kernel/time.h>
#include <pbl/kernel/work.h>
#include <pbl/logging/logging.h>
#include <pbl/util/bits.h>
#include <pbl/util/math.h>
#include <pbl/util/misc.h>

PBL_LOG_MODULE_DECLARE(driver_accel, CONFIG_DRIVER_IMU_LOG_LEVEL);

// Registers
#define BMA4_REG_CHIP_ID      0x00U
#define BMA4_REG_STATUS       0x03U
#define BMA4_REG_DATA_8       0x12U
#define BMA4_REG_INT_STAT_1   0x1dU
#define BMA4_REG_FIFO_LEN_0   0x24U
#define BMA4_REG_FIFO_DATA    0x26U
#define BMA4_REG_ACC_CONF     0x40U
#define BMA4_REG_ACC_RANGE    0x41U
#define BMA4_REG_FIFO_DOWNS   0x45U
#define BMA4_REG_FIFO_WTM_0   0x46U
#define BMA4_REG_FIFO_WTM_1   0x47U
#define BMA4_REG_FIFO_CONF_0  0x48U
#define BMA4_REG_FIFO_CONF_1  0x49U
#define BMA4_REG_INT1_IO_CTRL 0x53U
#define BMA4_REG_INT_LATCH    0x55U
#define BMA4_REG_INT_MAP_DATA 0x58U
#define BMA4_REG_PWR_CONF     0x7cU
#define BMA4_REG_PWR_CTRL     0x7dU
#define BMA4_REG_CMD          0x7eU

#define BMA423_CHIP_ID_VAL 0x13U
#define BMA4_STATUS_DRDY   PBL_BIT(7)

// Low-power duty-cycled averaging (perf_mode=0, BWP=AVG2 -> ~16 uA @ 25 Hz)
#define BMA4_ACC_CONF_LP_AVG2 (1U << 4)
#define BMA4_ODR_12_5HZ       0x05U
#define BMA4_ODR_25HZ         0x06U
#define BMA4_ODR_50HZ         0x07U
#define BMA4_ODR_100HZ        0x08U
#define BMA4_ODR_200HZ        0x09U

// Full scale: +/- 4g (4000 mg), 12-bit signed left-justified in 16-bit LE.
#define BMA4_RANGE_4G      0x01U
#define BMA4_SCALE_MG      4000
#define BMA4_S12_SCALE_DEN (2048 << 4)

#define BMA4_FIFO_CONF1_ACC_EN   PBL_BIT(6)
#define BMA4_INT1_ACTIVE_HIGH_PP (PBL_BIT(3) | PBL_BIT(1))
#define BMA4_INT_MAP_FFULL_INT1  PBL_BIT(0)
#define BMA4_INT_MAP_FWM_INT1    PBL_BIT(1)
#define BMA4_PWR_CONF_APS        PBL_BIT(0)
#define BMA4_PWR_CONF_SELF_WAKE  PBL_BIT(1)
#define BMA4_PWR_CTRL_ACC_EN     PBL_BIT(2)
#define BMA4_CMD_FIFO_FLUSH      0xb0U
#define BMA4_CMD_SOFT_RESET      0xb6U

static const struct pbl_bma423 *s_dev;

static bool prv_write_reg(uint8_t reg, uint8_t val) {
  return pbl_i2c_burst_write(&s_dev->i2c, reg, &val, 1U) == 0;
}

static bool prv_read_regs(uint8_t reg, uint8_t *buf, uint16_t len) {
  return pbl_i2c_burst_read(&s_dev->i2c, reg, buf, len) == 0;
}

// Disable Advance Power Save before consecutive writes or multi-chunk FIFO reads.
static bool prv_set_aps(bool enable) {
  const uint8_t val = (enable ? BMA4_PWR_CONF_APS : 0U) | BMA4_PWR_CONF_SELF_WAKE;
  if (!prv_write_reg(BMA4_REG_PWR_CONF, val)) {
    return false;
  }
  // Satisfy t_IDLE_wacc_sum both when leaving and entering APS.
  pbl_busy_wait_us(1000U);
  return true;
}

static int16_t prv_axis_mg(IMUCoordinateAxis axis, const uint8_t *raw) {
  const uint8_t off = s_dev->axis_map[axis] * 2U;
  const int16_t s16 = (int16_t)((uint16_t)raw[off] | ((uint16_t)raw[off + 1U] << 8));
  int32_t val = ((int32_t)s_dev->axis_dir[axis] * (s16 >> 4) * BMA4_SCALE_MG) / 2048;

  if (s_dev->state->rotated && (axis == AXIS_X || axis == AXIS_Y)) {
    val = -val;
  }
  return (int16_t)val;
}

static void prv_report_chunk(uint16_t count, uint64_t first_ts_us) {
  const int8_t rotate = s_dev->state->rotated ? -1 : 1;
  const AccelRawBatch batch = {
    .data = s_dev->state->raw_buf,
    .num_samples = count,
    .stride = BMA423_SAMPLE_BYTES,
    .axis =
        {
          [AXIS_X] =
              {.offset = s_dev->axis_map[AXIS_X] * 2U,
               .sign = (int8_t)(s_dev->axis_dir[AXIS_X] * rotate)},
          [AXIS_Y] =
              {.offset = s_dev->axis_map[AXIS_Y] * 2U,
               .sign = (int8_t)(s_dev->axis_dir[AXIS_Y] * rotate)},
          [AXIS_Z] = {.offset = s_dev->axis_map[AXIS_Z] * 2U, .sign = s_dev->axis_dir[AXIS_Z]},
        },
    .scale_num = BMA4_SCALE_MG,
    .scale_den = BMA4_S12_SCALE_DEN,
    .first_timestamp_us = first_ts_us,
    .sampling_interval_us = s_dev->state->sampling_interval_us,
  };

  pbl_accel_report_samples(&s_dev->accel, &batch);
}

// Caller must hold APS disabled so multi-chunk FIFO reads are not truncated when
// the FIFO level drops below watermark.
static uint16_t prv_drain_fifo_awake(void) {
  uint8_t len_buf[2];
  if (!prv_read_regs(BMA4_REG_FIFO_LEN_0, len_buf, sizeof(len_buf))) {
    PBL_LOG_ERR("Failed to read BMA423 FIFO length");
    return 0U;
  }

  uint16_t bytes = (uint16_t)(((uint16_t)(len_buf[1] & 0x3fU) << 8) | len_buf[0]);
  uint16_t total = bytes / BMA423_SAMPLE_BYTES;
  if (total == 0U) {
    return 0U;
  }
  if (total > BMA423_MAX_FIFO_SAMPLES) {
    total = BMA423_MAX_FIFO_SAMPLES;
  }

  const uint32_t interval_us = s_dev->state->sampling_interval_us;
  const uint64_t now_us = pbl_realtime_ms() * 1000ULL;
  uint64_t ts_us = now_us > (uint64_t)(total - 1U) * interval_us
                       ? now_us - (uint64_t)(total - 1U) * interval_us
                       : now_us;
  uint16_t drained = 0U;

  while (total > 0U) {
    const uint16_t chunk = PBL_MIN(total, (uint16_t)BMA423_CHUNK_SAMPLES);
    if (!prv_read_regs(BMA4_REG_FIFO_DATA, s_dev->state->raw_buf, chunk * BMA423_SAMPLE_BYTES)) {
      PBL_LOG_ERR("Failed to read BMA423 FIFO data");
      break;
    }
    prv_report_chunk(chunk, ts_us);
    ts_us += (uint64_t)chunk * interval_us;
    drained += chunk;
    total -= chunk;
  }

  return drained;
}

static uint16_t prv_drain_fifo(void) {
  if (!prv_set_aps(false)) {
    PBL_LOG_ERR("Failed to wake BMA423 for FIFO drain");
    return 0U;
  }
  const uint16_t drained = prv_drain_fifo_awake();
  (void)prv_set_aps(true);
  return drained;
}

static void prv_work_cb(void *data);

static void prv_int1_work(void) {
  uint8_t stat = 0U;

  (void)prv_read_regs(BMA4_REG_INT_STAT_1, &stat, 1U);
  if (s_dev->state->num_samples > 0U) {
    const uint16_t drained = prv_drain_fifo();
    if (drained > 0U && pbl_gpio_is_connected(&s_dev->int1_in) &&
        pbl_gpio_get(&s_dev->int1_in) > 0) {
      pbl_sys_work_call_high(prv_work_cb, (void *)prv_int1_work);
    }
  }
}

static void prv_work_cb(void *data) {
  void (*fn)(void) = data;

  pbl_accel_lock(&s_dev->accel);
  fn();
  pbl_accel_unlock(&s_dev->accel);
}

static void prv_int1_isr(void *arg) {
  (void)arg;
  pbl_sys_work_call_high_from_isr(prv_work_cb, (void *)prv_int1_work);
}

static int prv_init(const struct pbl_accel *accel) {
  uint8_t chip_id = 0U;
  int err;

  s_dev = PBL_CONTAINER_OF(accel, const struct pbl_bma423, accel);

  // Retry once in case a reset interrupted a previous I2C transaction.
  bool found = false;
  for (unsigned int attempt = 0U; attempt < 2U; attempt++) {
    if (prv_read_regs(BMA4_REG_CHIP_ID, &chip_id, 1U) && chip_id == BMA423_CHIP_ID_VAL) {
      found = true;
      break;
    }
    pbl_busy_wait_us(2000U);
  }
  if (!found) {
    PBL_LOG_ERR("BMA423 probe failed (id=0x%02x)", chip_id);
    return -ENODEV;
  }

  // Soft reset may reset the I2C interface before ACK; verify health in the writes below.
  (void)prv_write_reg(BMA4_REG_CMD, BMA4_CMD_SOFT_RESET);
  pbl_sleep_ms(20);

  if (!prv_set_aps(false) || !prv_write_reg(BMA4_REG_PWR_CTRL, 0U) ||
      !prv_write_reg(BMA4_REG_ACC_RANGE, BMA4_RANGE_4G) ||
      !prv_write_reg(BMA4_REG_FIFO_DOWNS, 0x80U) || !prv_write_reg(BMA4_REG_FIFO_CONF_0, 0U) ||
      !prv_write_reg(BMA4_REG_FIFO_CONF_1, 0U) ||
      !prv_write_reg(BMA4_REG_INT1_IO_CTRL, BMA4_INT1_ACTIVE_HIGH_PP) ||
      !prv_write_reg(BMA4_REG_INT_LATCH, 0U) || !prv_write_reg(BMA4_REG_INT_MAP_DATA, 0U) ||
      !prv_set_aps(true)) {
    PBL_LOG_ERR("BMA423 register init failed");
    return -EIO;
  }

  if (s_dev->int1.intc != nullptr) {
    err = pbl_device_init(&s_dev->int1.intc->dev);
    if (err != 0) {
      return err;
    }
    err = pbl_gpio_configure(&s_dev->int1_in, PBL_GPIO_INPUT);
    if (err != 0) {
      return err;
    }
    err = pbl_intc_request(&s_dev->int1, prv_int1_isr, nullptr);
    if (err != 0) {
      return err;
    }
    err = pbl_intc_enable(&s_dev->int1);
    if (err != 0) {
      return err;
    }
  }

  PBL_LOG_DBG("BMA423 initialized (id=0x%02x)", chip_id);
  return 0;
}

static int prv_set_rotated(const struct pbl_accel *accel, bool rotated) {
  (void)accel;
  s_dev->state->rotated = rotated;
  return 0;
}

static int prv_set_sampling_interval(const struct pbl_accel *accel, uint32_t interval_us,
                                     uint32_t *actual_us) {
  (void)accel;
  uint8_t odr = 0U;
  uint32_t actual = 0U;

  if (interval_us == 0U) {
    actual = 0U;
  } else if (interval_us >= 80000U) {
    odr = BMA4_ODR_12_5HZ;
    actual = 80000U;
  } else if (interval_us >= 40000U) {
    odr = BMA4_ODR_25HZ;
    actual = 40000U;
  } else if (interval_us >= 20000U) {
    odr = BMA4_ODR_50HZ;
    actual = 20000U;
  } else if (interval_us >= 10000U) {
    odr = BMA4_ODR_100HZ;
    actual = 10000U;
  } else {
    odr = BMA4_ODR_200HZ;
    actual = 5000U;
  }

  if (!prv_set_aps(false)) {
    return -EIO;
  }
  bool ok;
  if (actual == 0U) {
    ok = prv_write_reg(BMA4_REG_PWR_CTRL, 0U);
  } else {
    ok = prv_write_reg(BMA4_REG_ACC_CONF, BMA4_ACC_CONF_LP_AVG2 | odr) &&
         prv_write_reg(BMA4_REG_PWR_CTRL, BMA4_PWR_CTRL_ACC_EN);
  }
  ok = prv_set_aps(true) && ok;
  if (!ok) {
    return -EIO;
  }

  s_dev->state->sampling_interval_us = actual;
  *actual_us = actual;
  return 0;
}

static uint32_t prv_get_sampling_interval(const struct pbl_accel *accel) {
  (void)accel;
  return s_dev->state->sampling_interval_us;
}

static uint32_t prv_get_max_num_samples(const struct pbl_accel *accel) {
  (void)accel;
  return BMA423_MAX_FIFO_SAMPLES;
}

static int prv_set_num_samples(const struct pbl_accel *accel, uint32_t num_samples) {
  (void)accel;
  if (num_samples > 0U && s_dev->int1.intc == nullptr) {
    return -ENOTSUP;
  }
  if (num_samples > BMA423_MAX_FIFO_SAMPLES) {
    num_samples = BMA423_MAX_FIFO_SAMPLES;
  }

  if (!prv_set_aps(false)) {
    return -EIO;
  }

  if (s_dev->state->num_samples > 0U) {
    (void)prv_drain_fifo_awake();
  }

  bool ok =
      prv_write_reg(BMA4_REG_INT_MAP_DATA, 0U) && prv_write_reg(BMA4_REG_CMD, BMA4_CMD_FIFO_FLUSH);
  if (ok && num_samples == 0U) {
    ok = prv_write_reg(BMA4_REG_FIFO_CONF_1, 0U);
  } else if (ok) {
    const uint16_t wm_bytes = (uint16_t)(num_samples * BMA423_SAMPLE_BYTES);
    ok = prv_write_reg(BMA4_REG_FIFO_WTM_0, (uint8_t)(wm_bytes & 0xffU)) &&
         prv_write_reg(BMA4_REG_FIFO_WTM_1, (uint8_t)(wm_bytes >> 8)) &&
         prv_write_reg(BMA4_REG_FIFO_CONF_1, BMA4_FIFO_CONF1_ACC_EN) &&
         prv_write_reg(BMA4_REG_INT_MAP_DATA, BMA4_INT_MAP_FWM_INT1 | BMA4_INT_MAP_FFULL_INT1);
  }
  ok = prv_set_aps(true) && ok;
  if (!ok) {
    return -EIO;
  }

  s_dev->state->num_samples = (uint16_t)num_samples;
  return 0;
}

static int prv_peek(const struct pbl_accel *accel, struct pbl_accel_sample *sample) {
  (void)accel;
  const bool suspended = s_dev->state->sampling_interval_us == 0U;
  uint8_t raw[BMA423_SAMPLE_BYTES];
  int ret = 0;

  if (suspended) {
    if (!prv_set_aps(false)) {
      return -EIO;
    }
    if (!prv_write_reg(BMA4_REG_ACC_CONF, BMA4_ACC_CONF_LP_AVG2 | BMA4_ODR_100HZ) ||
        !prv_write_reg(BMA4_REG_PWR_CTRL, BMA4_PWR_CTRL_ACC_EN)) {
      (void)prv_set_aps(true);
      return -EIO;
    }
    uint8_t status = 0U;
    ret = PBL_POLL_SLEEP_MS(
        prv_read_regs(BMA4_REG_STATUS, &status, 1U) && (status & BMA4_STATUS_DRDY) != 0U, 2U, 50U);
  }

  if (ret == 0 && !prv_read_regs(BMA4_REG_DATA_8, raw, sizeof(raw))) {
    ret = -EIO;
  }

  if (suspended) {
    (void)prv_write_reg(BMA4_REG_PWR_CTRL, 0U);
    (void)prv_set_aps(true);
  }

  if (ret != 0) {
    return ret;
  }

  sample->x = prv_axis_mg(AXIS_X, raw);
  sample->y = prv_axis_mg(AXIS_Y, raw);
  sample->z = prv_axis_mg(AXIS_Z, raw);
  sample->timestamp_us = pbl_realtime_ms() * 1000ULL;
  return 0;
}

// ponytail: hardware shake/double-tap requires Bosch's 6 KB config blob; Watchy has no backlight
// so skipping it saves flash on 95%-full watchy_v1.
const struct pbl_accel_ops pbl_bma423_ops = {
  .init = prv_init,
  .set_rotated = prv_set_rotated,
  .set_sampling_interval = prv_set_sampling_interval,
  .get_sampling_interval = prv_get_sampling_interval,
  .set_num_samples = prv_set_num_samples,
  .get_max_num_samples = prv_get_max_num_samples,
  .peek = prv_peek,
};

#include PBL_DT_INSTANCES(bosch_bma423)
