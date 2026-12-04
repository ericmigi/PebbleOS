/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <pbl/drivers/spi.h>

struct pbl_spi_esp32 {
  struct pbl_spi_bus bus;
  uintptr_t base;
};

extern const struct pbl_spi_bus_ops pbl_spi_esp32_ops;

#define PBL_SPI_ESP32_DEFINE(sym, name, addr, ...)                              \
  PBL_SPI_BUS_STATE_DEFINE(sym, __VA_ARGS__);                                    \
  PBL_DEVICE_INSTANCE(sym, struct pbl_spi_esp32, struct pbl_spi_bus, bus) {        \
    .bus = PBL_SPI_BUS_INIT(sym, name, NULL, &pbl_spi_esp32_ops),                   \
    .base = (addr),                                                              \
  }
