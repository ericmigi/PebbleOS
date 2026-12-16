/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <pbl/drivers/display/ssd1677.h>
#include <pbl/drivers/pinctrl.h>
#include <pbl/kernel/delay.h>

static inline void epd_probe_reg(const struct pbl_display_ssd1677 *epd, uint8_t cmd, uint8_t *data,
                                 size_t count) {
  const struct pbl_gpio *sda = &epd->probe_data;
  const struct pbl_gpio *clk = &epd->probe_clock;
  const struct pbl_gpio *cs = &epd->spi.bus->cs_gpios[epd->spi.cs];

  (void)pbl_gpio_configure(clk, PBL_GPIO_OUTPUT_LOW);
  (void)pbl_gpio_configure(sda, PBL_GPIO_OUTPUT_LOW);
  (void)pbl_gpio_set(&epd->dc, false);
  (void)pbl_gpio_set(cs, true);
  for (unsigned i = 0; i < 8; i++, cmd <<= 1) {
    (void)pbl_gpio_set(sda, (cmd & 0x80U) != 0U);
    pbl_busy_wait_us(1);
    (void)pbl_gpio_set(clk, true);
    pbl_busy_wait_us(1);
    (void)pbl_gpio_set(clk, false);
  }
  (void)pbl_gpio_set(&epd->dc, true);
  (void)pbl_gpio_configure(sda, PBL_GPIO_INPUT);
  for (size_t i = 0; i < count; i++) {
    uint8_t value = 0;
    for (unsigned j = 0; j < 8; j++) {
      pbl_busy_wait_us(1);
      value = (value << 1) | (pbl_gpio_get(sda) > 0);
      (void)pbl_gpio_set(clk, true);
      pbl_busy_wait_us(1);
      (void)pbl_gpio_set(clk, false);
    }
    data[i] = value;
  }
  (void)pbl_gpio_set(cs, false);
}
