/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <errno.h>
#include <string.h>

#include <pbl/drivers/accel.h>
#include <pbl/drivers/i2c.h>
#include <pbl/kernel/delay.h>
#include <pbl/kernel/time.h>

#include <clar.h>

extern const struct pbl_accel test_accel;

static uint8_t s_regs[64];
static unsigned s_transfers, s_fail, s_elapsed, s_shutdowns, s_disables, s_enabled_at;

uint64_t pbl_realtime_ms(void) {
  return s_elapsed;
}

void pbl_sleep_ms(uint32_t ms) {
  s_elapsed += ms;
}

int pbl_i2c_transfer(const struct pbl_i2c_dev *dev, struct pbl_i2c_msg *msgs, uint8_t count) {
  cl_assert_equal_i(dev->addr, 0x6a);
  cl_assert_equal_i(msgs[0].flags, PBL_I2C_MSG_WRITE);
  uint8_t reg = msgs[0].buf[0];
  bool fail = ++s_transfers == s_fail;
  if (count == 1) {
    cl_assert_equal_i(msgs[0].len, 2);
    uint8_t value = msgs[0].buf[1];
    cl_assert(reg == 2 || reg == 3 || reg == 8);
    if (reg == 8) {
      cl_assert(value == 0 || value == 1);
      s_disables += value == 0;
    }
    s_shutdowns += reg == 2 && value == 0x41;
    if (!fail) {
      s_regs[reg] = value;
      if (reg == 8 && value == 1) {
        s_enabled_at = s_elapsed;
      }
    }
  } else {
    cl_assert_equal_i(count, 2);
    cl_assert_equal_i(msgs[1].flags, PBL_I2C_MSG_READ);
    cl_assert(reg + msgs[1].len <= sizeof(s_regs));
    if (reg == 0x2e) {
      // The first sample after wake can saturate. Let the sensor settle.
      cl_assert(s_elapsed - s_enabled_at >= 60);
    }
    if (reg == 0x35) {
      cl_assert_equal_i(msgs[1].len, 6);
      cl_assert_equal_i(s_regs[2], 0x40);
      cl_assert_equal_i(s_regs[3], 6);
      cl_assert_equal_i(s_regs[8], 1);
    }
    memcpy(msgs[1].buf, s_regs + reg, msgs[1].len);
  }
  return fail ? -EIO : 0;
}

void test_qmi8658__initialize(void) {
  memset(test_accel.dev.state, 0, sizeof(*test_accel.dev.state));
  memset(s_regs, 0, sizeof(s_regs));
  s_transfers = s_fail = s_elapsed = s_shutdowns = s_disables = s_enabled_at = 0;
  s_regs[0] = 5;
  s_regs[0x2e] = 1;
}

void test_qmi8658__unknown_device_is_never_written(void) {
  s_regs[0] = 0xff;
  cl_assert_equal_i(pbl_device_init(&test_accel.dev), -ENODEV);
  struct pbl_accel_sample sample;
  cl_assert_equal_i(pbl_accel_peek(&test_accel, &sample), -ENODEV);
  cl_assert_equal_i(s_transfers, 1);
}

void test_qmi8658__only_wakes_on_peek(void) {
  cl_assert_equal_i(pbl_device_init(&test_accel.dev), 0);
  cl_assert_equal_i(s_regs[2], 0x41);
  cl_assert_equal_i(pbl_accel_set_sampling_interval(&test_accel, 100000, nullptr), -ENOTSUP);
  cl_assert_equal_i(pbl_accel_set_num_samples(&test_accel, 1), -ENOTSUP);
  cl_assert_equal_i(s_transfers, 3);

  s_regs[0x36] = 0x40;
  s_regs[0x38] = 0xe0;
  s_regs[0x3a] = 0x80;
  struct pbl_accel_sample sample;
  cl_assert_equal_i(pbl_accel_peek(&test_accel, &sample), 0);
  cl_assert_equal_i(sample.x, 1000);
  cl_assert_equal_i(sample.y, -500);
  cl_assert_equal_i(sample.z, -2000);
  cl_assert_equal_i(sample.timestamp_us, 60000);
  cl_assert_equal_i(s_regs[8], 0);
  cl_assert_equal_i(s_regs[2], 0x41);
}

void test_qmi8658__timeout_powers_down(void) {
  cl_assert_equal_i(pbl_device_init(&test_accel.dev), 0);
  s_regs[0x2e] = 0;
  struct pbl_accel_sample sample;
  cl_assert_equal_i(pbl_accel_peek(&test_accel, &sample), -ETIMEDOUT);
  cl_assert_equal_i(s_elapsed, 100);
  cl_assert_equal_i(s_regs[8], 0);
  cl_assert_equal_i(s_regs[2], 0x41);
}

void test_qmi8658__shutdown_attempted_at_every_failure_point(void) {
  cl_assert_equal_i(pbl_device_init(&test_accel.dev), 0);
  for (s_fail = 1; s_fail <= 7; s_fail++) {
    s_transfers = s_shutdowns = s_disables = 0;
    struct pbl_accel_sample sample;
    bool retry = s_fail >= 6;
    cl_assert_equal_i(pbl_accel_peek(&test_accel, &sample), retry ? 0 : -EIO);
    cl_assert_equal_i(s_disables, retry ? 2 : 1);
    cl_assert_equal_i(s_shutdowns, retry ? 2 : 1);
    cl_assert_equal_i(s_regs[8], 0);
    cl_assert_equal_i(s_regs[2], 0x41);
  }
}
