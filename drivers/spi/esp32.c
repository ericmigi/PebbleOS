/* SPDX-License-Identifier: Apache-2.0 */

#include <errno.h>
#include <string.h>

#include <pbl/devicetree.h>
#include <pbl/drivers/spi/esp32.h>
#include <pbl/kernel/delay.h>
#include <pbl/kernel/mmio.h>
#include <pbl/util/math.h>
#include <pbl/util/misc.h>

#include <devicetree/regs.h>
#include <hardware/esp32c3_gpio.h>

#define DPORT_CLK   0x3ff000c0U
#define DPORT_RESET 0x3ff000c4U
#define VSPI_CLK    PBL_BIT(16)
#define IO_MUX      0x3ff49000U
#define VSPI_FUNC   (1U << 12)
#define APB_HZ      PBL_DT_PROP_CLK_APB_CLOCK_FREQUENCY

#define SPI_CMD       0x00U
#define SPI_CLOCK     0x18U
#define SPI_USER      0x1cU
#define SPI_MOSI_DLEN 0x28U
#define SPI_PIN       0x34U
#define SPI_W0        0x80U
#define SPI_USR       PBL_BIT(18)
#define SPI_USR_MOSI  PBL_BIT(27)

static uint32_t s_clock;

static uintptr_t prv_base(const struct pbl_spi_bus *bus) {
  return PBL_CONTAINER_OF(bus, const struct pbl_spi_esp32, bus)->base;
}

static int prv_init(const struct pbl_spi_bus *bus) {
  pbl_modifyl(0, VSPI_CLK, DPORT_CLK);
  pbl_modifyl(VSPI_CLK, 0, DPORT_RESET);
  pbl_modifyl(IO_MUX_MCU_SEL_MASK, VSPI_FUNC, IO_MUX + ESP32C3_IO_MUX_GPIO_OFFSET(18));
  pbl_modifyl(IO_MUX_MCU_SEL_MASK, VSPI_FUNC, IO_MUX + ESP32C3_IO_MUX_GPIO_OFFSET(23));

  pbl_writel(7U, prv_base(bus) + SPI_PIN);
  pbl_writel(SPI_USR_MOSI, prv_base(bus) + SPI_USER);
  pbl_modifyl(VSPI_CLK, 0, DPORT_CLK);
  return 0;
}

static int prv_configure(const struct pbl_spi_bus *bus, const struct pbl_spi_dev *dev) {
  (void)bus;
  if ((dev->mode & ~PBL_SPI_CS_HIGH) != PBL_SPI_MODE_0 || dev->max_hz == 0) {
    return -ENOTSUP;
  }

  uint32_t div = (APB_HZ - 1U) / dev->max_hz + 1U;
  if (div > 64U) {
    return -ENOTSUP;
  }
  s_clock = div == 1 ? PBL_BIT(31) : ((div - 1) << 12) | ((div / 2 - 1) << 6) | (div - 1);
  return 0;
}

static void prv_enable(const struct pbl_spi_bus *bus) {
  pbl_modifyl(0, VSPI_CLK, DPORT_CLK);
  pbl_writel(s_clock, prv_base(bus) + SPI_CLOCK);
}

static void prv_disable(const struct pbl_spi_bus *bus) {
  (void)bus;
  pbl_modifyl(VSPI_CLK, 0, DPORT_CLK);
}

static int prv_start(const struct pbl_spi_bus *bus, const struct pbl_spi_xfer *xfer) {
  if (xfer->rx_buf != NULL) {
    return -ENOTSUP;
  }

  const uintptr_t base = prv_base(bus);
  const uint8_t *tx = xfer->tx_buf;
  const uint32_t limit = (uint32_t)(((uint64_t)2000U * pbl_cycles_per_sec()) / 1000000U);

  for (uint32_t offset = 0; offset < xfer->len;) {
    const uint32_t size = PBL_MIN(xfer->len - offset, 64U);
    if (tx == NULL) {
      for (uint32_t i = 0; i < size; i += sizeof(uint32_t)) {
        pbl_writel(0U, base + SPI_W0 + i);
      }
    } else if (size == 64U) {
      uint32_t words[16];
      memcpy(words, tx + offset, sizeof(words));
      for (uint32_t i = 0; i < 16U; ++i) {
        pbl_writel(words[i], base + SPI_W0 + i * sizeof(uint32_t));
      }
    } else {
      for (uint32_t i = 0; i < size; i += sizeof(uint32_t)) {
        uint32_t value = 0;
        memcpy(&value, tx + offset + i, PBL_MIN(size - i, sizeof(value)));
        pbl_writel(value, base + SPI_W0 + i);
      }
    }
    pbl_writel(size * 8U - 1U, base + SPI_MOSI_DLEN);
    pbl_writel(SPI_USR, base + SPI_CMD);
    const uint32_t start = pbl_cycle_get_32();
    for (;;) {
      const bool expired = (pbl_cycle_get_32() - start) >= limit;
      if ((pbl_readl(base + SPI_CMD) & SPI_USR) == 0U) {
        break;
      }
      if (expired) {
        return -ETIMEDOUT;
      }
    }
    offset += size;
  }

  pbl_spi_bus_complete(bus, 0);
  return 0;
}

const struct pbl_spi_bus_ops pbl_spi_esp32_ops = {
  .init = prv_init,
  .configure = prv_configure,
  .enable = prv_enable,
  .disable = prv_disable,
  .start = prv_start,
};

#include PBL_DT_INSTANCES(esp_esp32_vspi)
