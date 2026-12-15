# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

pbl_clar_test(test_qmi8658
  SOURCES
    drivers/base/device.c
    drivers/imu/accel.c
    drivers/imu/qmi8658.c
  INCLUDES
    tests/drivers/imu/fixtures
  DEFINES
    CONFIG_DEVICE_LOG_LEVEL=0
    CONFIG_DRIVER_IMU_LOG_LEVEL=0
)
