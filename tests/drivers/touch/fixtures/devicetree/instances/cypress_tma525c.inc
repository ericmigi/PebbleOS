/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

PBL_DEVICE_STATE_DEFINE(bus);
PBL_DEVICE_STATE_DEFINE(intc);
static const struct pbl_i2c_bus bus = {.dev = PBL_DEVICE_INIT(bus, "i2c", nullptr, nullptr)};
static const struct pbl_intc intc = {.dev = PBL_DEVICE_INIT(intc, "intc", nullptr, nullptr)};

PBL_TMA525C_DEFINE(test_panel, &bus, 0x24, PBL_IRQ_SPEC(&intc, 11, 2),
                   PBL_GPIO(nullptr, 11, PBL_GPIO_ACTIVE_LOW | PBL_GPIO_PULL_UP),
                   PBL_GPIO(nullptr, 10, PBL_GPIO_ACTIVE_LOW), 480, 800);
