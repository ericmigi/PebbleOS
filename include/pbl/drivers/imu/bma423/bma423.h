/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdint.h>

#include <pbl/drivers/accel.h>
#include <pbl/drivers/gpio.h>
#include <pbl/drivers/i2c.h>
#include <pbl/drivers/intc.h>

/** @cond INTERNAL_HIDDEN */
#define BMA423_SAMPLE_BYTES     6U
#define BMA423_CHUNK_SAMPLES    25U
#define BMA423_MAX_FIFO_SAMPLES 160U

struct pbl_bma423_state {
  bool rotated;
  uint32_t sampling_interval_us;
  uint16_t num_samples;
  uint8_t raw_buf[BMA423_CHUNK_SAMPLES * BMA423_SAMPLE_BYTES];
};

struct pbl_bma423 {
  struct pbl_accel accel;
  struct pbl_bma423_state *state;
  struct pbl_i2c_dev i2c;
  struct pbl_irq_spec int1;
  struct pbl_gpio int1_in;
  uint8_t axis_map[3];
  int8_t axis_dir[3];
};

extern const struct pbl_accel_ops pbl_bma423_ops;

#define PBL_BMA423_DEFINE(sym, _bus, _addr, ...)                                \
  PBL_ACCEL_STATE_DEFINE(sym);                                                  \
  static struct pbl_bma423_state sym##_bma423_state;                            \
  PBL_DEVICE_INSTANCE(sym, struct pbl_bma423, struct pbl_accel, accel) {        \
    .accel = PBL_ACCEL_INIT(sym, "bma423", &(_bus)->dev, &pbl_bma423_ops),      \
    .state = &sym##_bma423_state, .i2c = PBL_I2C_DEV(_bus, _addr), __VA_ARGS__, \
  }
/** @endcond */
