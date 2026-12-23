// SPDX-License-Identifier: Apache-2.0
// ED047TC1 on the T5 S3 Pro. LCD_CAM and TX0 are dedicated to the panel.
// Register fields follow ESP32-S3 lcd_cam_reg.h, gpio_reg.h and gdma_reg.h.
#include "panel.h"

#include <errno.h>
#include <string.h>

#include <pbl/drivers/i2c.h>
#include <pbl/kernel/delay.h>
#include <pbl/kernel/mmio.h>
#include <pbl/kernel/section.h>
#include <pbl/soc/esp32s3/core1.h>
#include <pbl/util/bits.h>

#include <devicetree/regs.h>
#define LCD(offset)  (0x60041000u + (offset))
#define DMA(offset)  (PBL_DT_REG_GDMA + (offset))
#define GPIO(offset) (PBL_DT_REG_GPIO + (offset))
enum {
  LE = 42,
  STV = 45,
  CKV = 48,
  LCD_DONE = 2,
  ROW_BYTES = 240,
  CYCLES_US = 240
};
static struct pbl_i2c_dev s_io, s_pmic;
static struct t5_row s_rows[2];
static struct {
  uint32_t flags;
  const void *data;
  void *next;
} s_desc;
uint16_t t5_spread[2][256];

// Core 1's
static __attribute__((section(".sram2.t5"), aligned(16))) uint8_t s_core1_stack[2048];
static volatile bool s_run, s_parked, s_failed;
static void prv_core1(void);

static int prv_wait(const struct pbl_i2c_dev *io, uint8_t reg, uint8_t mask, uint8_t expected) {
  uint64_t start = pbl_uptime_ms();
  do {
    uint8_t v;
    if (!pbl_i2c_reg_read_byte(io, reg, &v) && (v & mask) == expected)
      return 0;
    pbl_sleep_ms(2);
  } while (pbl_uptime_ms() - start < 350);
  return -ETIMEDOUT;
}
static int prv_control(uint8_t v) {
  return pbl_i2c_reg_write_byte(&s_io, 3, v);
}
#ifdef T5_SCAN_LOG
// Calibration builds: the cycle counter after each power step (kinds a to m), for t5scans
#include <pbl_arch_cycle.h>
void t5_scan_log(char kind, uint32_t cycles);
#define STEP(kind) t5_scan_log(kind, arch_cycle_get_32())
#else
#define STEP(kind) ((void)0)
#endif
int t5_power(bool on) {
  if (!on) {
    STEP('j');
    int ret = prv_control(0x20);
    STEP('k');
    pbl_sleep_ms(2);
    if (prv_control(0) || prv_wait(&s_io, 1, 0x40, 0)) {
      prv_control(0);
      return -EIO;
    }
    STEP('m');
    return ret;
  }
  // Same sequence and -1.56 V VCOM as the calibrated lab reader.
  STEP('a');
  if (prv_control(0x21))
    return -EIO;
  STEP('b');
  pbl_sleep_ms(5);
  STEP('c');
  if (prv_control(0x29) || prv_control(0x39))
    return -EIO;
  STEP('d');
  if (prv_wait(&s_io, 1, 0x40, 0x40))
    return -EIO;
  STEP('e');
  if (pbl_i2c_reg_write_byte(&s_pmic, 1, 0x3f) || pbl_i2c_reg_write_byte(&s_pmic, 4, 0) ||
      pbl_i2c_reg_write_byte(&s_pmic, 3, 156))
    return -EIO;
  STEP('f');
  if (prv_wait(&s_pmic, 15, 0xfa, 0xfa))
    return -EIO;
  STEP('g');
  if (prv_control(0x3b))
    return -EIO;
  STEP('h');
  return 0;
}
#ifdef T5_SCAN_LOG
// Calibration builds, panel idle: the rails on and off with PWR_GOOD read as fast as the bus allows.
// out: cycles and reads from the write that starts them to PWR_GOOD high; from the write of 0x20 to
// PWR_GOOD low, at most 40 reads; from the write of 0 after that to PWR_GOOD low.
static void prv_pg_poll(uint8_t want, uint32_t most, uint32_t *out) {
  const uint32_t start = arch_cycle_get_32();
  uint32_t n = 0U;
  uint8_t v = (uint8_t)~want;
  while (n < most && (pbl_i2c_reg_read_byte(&s_io, 1, &v) || (v & 0x40) != want))
    n++;
  out[0] = arch_cycle_get_32() - start;
  out[1] = n;
}
int t5_pg_test(uint32_t out[6]) {
  if (prv_control(0x21))
    return -EIO;
  pbl_sleep_ms(5);
  if (prv_control(0x29) || prv_control(0x39))
    return -EIO;
  prv_pg_poll(0x40, 400U, out);
  if (pbl_i2c_reg_write_byte(&s_pmic, 1, 0x3f) || pbl_i2c_reg_write_byte(&s_pmic, 4, 0) ||
      pbl_i2c_reg_write_byte(&s_pmic, 3, 156) || prv_wait(&s_pmic, 15, 0xfa, 0xfa) || prv_control(0x3b))
    return -EIO;
  pbl_sleep_ms(20);
  if (prv_control(0x20))
    return -EIO;
  prv_pg_poll(0, 40U, out + 2);
  if (prv_control(0))
    return -EIO;
  prv_pg_poll(0, 400U, out + 4);
  return 0;
}
#endif
static inline void prv_edge(int pin, bool up) {
  pbl_writel(PBL_BIT(pin - 32), GPIO(up ? 0x14 : 0x18));
}
static void prv_route(unsigned pin, unsigned signal) {
  // GPIO matrix function 1, drive strength 2, peripheral or GPIO data.
  pbl_writel((1u << 12) | (2u << 10), PBL_DT_REG_IO_MUX + 4u * (pin + 1));
  pbl_writel(signal | PBL_BIT(10), GPIO(0x554 + 4 * pin));
  pbl_writel(PBL_BIT(pin % 32), GPIO(pin < 32 ? 0x24 : 0x30));
}
// A partial descriptor may never generate EOF. Reset both ends of the
// transfer and flush the LCD FIFO before allowing another panel scan.
static void prv_reset_transfer(void) {
  pbl_writel(1, DMA(0x60));
  pbl_writel(8, DMA(0x60));
  pbl_writel(5, DMA(0xa8));
  pbl_writel(UINT32_MAX, DMA(0x74));
  pbl_writel(PBL_BIT(28), LCD(0x14));
  pbl_writel(PBL_BIT(27), LCD(0x18));
  // PLL160 / 2 / 2 = 40 MHz, idle high, 8-bit continuous data phase.
  pbl_writel(PBL_BIT(31) | (3u << 29) | (2u << 9) | PBL_BIT(7) | 1, LCD(0));
  pbl_writel(PBL_BIT(24) | PBL_BIT(13), LCD(0x14));
  pbl_writel(LCD_DONE, LCD(0x64));
  pbl_writel(LCD_DONE, LCD(0x70));
}

int t5_bus_init(struct pbl_i2c_dev io) {
  s_io = io;
  s_pmic = (struct pbl_i2c_dev)PBL_I2C_DEV(io.bus, 0x68);
  if (prv_control(0) || pbl_i2c_reg_write_byte(&io, 5, 0) || pbl_i2c_reg_write_byte(&io, 7, 0xc4) ||
      pbl_i2c_reg_write_byte(&io, 2, 255) || pbl_i2c_reg_write_byte(&io, 6, 0))
    return -EIO;
  // First pixel goes to the high pair of the first byte.
  for (unsigned i = 0; i < 256; i++)
    for (int j = 0; j < 8; j++)
      if ((i >> j) & 1u) {
        t5_spread[0][i] |= PBL_BIT((j / 4) * 8 + 6 - 2 * (j % 4));
        t5_spread[1][i] |= PBL_BIT((1 - j / 4) * 8 + 2 * (j % 4));
      }
  prv_edge(LE, false);
  prv_edge(STV, true);
  prv_edge(CKV, true);
  prv_route(LE, 256);
  prv_route(STV, 256);
  prv_route(CKV, 256);
  unsigned clocks = PBL_BIT(8) | PBL_BIT(6);
  pbl_modifyl(0, clocks, PBL_DT_REG_SYSTEM + 0x1c);
  pbl_modifyl(clocks, 0, PBL_DT_REG_SYSTEM + 0x24);
  prv_reset_transfer();
  static const uint8_t pins[] = {5, 6, 7, 15, 16, 17, 18, 8};
  for (int i = 0; i < 8; i++)
    prv_route(pins[i], 133 + i);
  prv_route(4, 154);
  prv_route(41, 132);
  esp32s3_core1_start(prv_core1, s_core1_stack, sizeof s_core1_stack);
  while (!s_parked)
    pbl_sleep_ms(1);
  esp32s3_core1_clock(false);
  return 0;
}
static inline uint32_t prv_ticks(void) {
  uint32_t n;
  __asm__ volatile("rsr.ccount %0" : "=a"(n));
  return n;
}
static inline void prv_wait_ticks(uint32_t start, uint32_t cycles) {
  while (prv_ticks() - start < cycles) {
  }
}
static PBL_ALWAYS_INLINE void prv_us(int delay) {
  prv_wait_ticks(prv_ticks(), delay * CYCLES_US);
}
PBL_SECTION_RAM static int prv_scan(void) {
  prv_edge(CKV, true);
  prv_us(7);
  prv_edge(STV, false);
  prv_us(10);
  prv_edge(CKV, false);
  prv_us(1);
  prv_edge(CKV, true);
  prv_us(8);
  prv_edge(STV, true);
  prv_us(10);
  for (int i = 0; i < 3; i++) {
    prv_edge(CKV, false);
    prv_us(1);
    prv_edge(CKV, true);
    prv_us(18);
  }
  prv_edge(CKV, false);
  t5_prepare(0, &s_rows[0]);
  for (int gate = 0; gate <= T5_W; gate++) {
    uint32_t start = prv_ticks();
    prv_edge(CKV, true);
    pbl_writel(LCD_DONE, LCD(0x70));
    s_desc.data = &s_rows[gate & 1];
    s_desc.flags = ROW_BYTES | (ROW_BYTES << 12) | PBL_BIT(30) | PBL_BIT(31);
    __asm__ volatile("memw" ::: "memory");
    pbl_writel(((uintptr_t)&s_desc & 0xfffff) | PBL_BIT(21), DMA(0x80));
    prv_us(1);
    // Not pbl_modifyl(): it masks interrupts through a function in flash
    pbl_writel(pbl_readl(LCD(0x14)) | PBL_BIT(20), LCD(0x14));
    pbl_writel(pbl_readl(LCD(0x14)) | PBL_BIT(27), LCD(0x14));
    if (gate + 1 < T5_W)
      t5_prepare(gate + 1, &s_rows[(gate + 1) & 1]);
    else if (gate + 1 == T5_W)
      for (int i = 0; i < T5_WORDS; i++)
        s_rows[T5_W & 1].out[i][0] = s_rows[T5_W & 1].out[i][1] = 0;
    for (;;) {
      const uint32_t waited = prv_ticks() - start;
      if (pbl_readl(LCD(0x68)) & LCD_DONE)
        break;
      if (waited > CYCLES_US * 1000) {
        prv_edge(CKV, false);
        pbl_writel(PBL_BIT(20), DMA(0x80));
        prv_reset_transfer();
        return -ETIMEDOUT;
      }
    }
    prv_wait_ticks(start, CYCLES_US * 20);
    if (gate < T5_W) {
      prv_edge(CKV, false);
      prv_edge(LE, true);
      prv_wait_ticks(prv_ticks(), 90);
      prv_edge(LE, false);
      prv_wait_ticks(prv_ticks(), 60);
    }
    esp32s3_core1_checkpoint();  // the gates are off
  }
  return 0;
}

// Core 1: scans on its own clock, whatever core 0 is doing
PBL_SECTION_RAM static void prv_core1(void) {
  const uint32_t period = CYCLES_US * 1000000 / T5_HZ;
  for (;;) {
    s_parked = true;
    while (!s_run)
      esp32s3_core1_checkpoint();
    s_parked = false;
    uint32_t start = prv_ticks();
    while (s_run && !s_failed) {
      t5_frame_begin();
      if (prv_scan()) {
        s_failed = true;
        break;
      }
      t5_frame_end();
      while (prv_ticks() - start < period)
        esp32s3_core1_checkpoint();
      start += period;
      if (prv_ticks() - start > period)  // over a scan late
        start = prv_ticks();
    }
    while (s_run)
      esp32s3_core1_checkpoint();
  }
}

void t5_run(bool on) {
  if (on) {
    s_failed = false;
    if (!s_run && !esp32s3_core1_on)
      esp32s3_core1_clock(true);
    s_run = true;
    while (s_parked) {
    }
    return;
  }
  s_run = false;
  while (!s_parked)
    pbl_sleep_ms(1);
  esp32s3_core1_clock(false);
}
bool t5_failed(void) {
  return s_failed;
}
