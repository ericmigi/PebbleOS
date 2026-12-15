/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

PBL_DEVICE_STATE_DEFINE(bus);
static const struct pbl_i2c_bus bus = {.dev = PBL_DEVICE_INIT(bus, "i2c", nullptr, nullptr)};
QMI8658_DEFINE(test_accel, &bus, 0x6a);
