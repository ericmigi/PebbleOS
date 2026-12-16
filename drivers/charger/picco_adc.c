/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-FileCopyrightText: 2019-2023 Espressif Systems (Shanghai) CO LTD */
/* SPDX-License-Identifier: Apache-2.0 */

// Picco battery voltage measurement.
// FreeInk's Picco profile specifies GPIO1 (ADC1_CH0), 12 dB, a 2:1 divider and three samples.
// ESP-IDF esp32s3: soc/{sens,efuse,rtc_io,io_mux}_reg.h, hal/{adc,sar_ctrl,regi2c_ctrl}_ll.h.
#include <errno.h>
#include <stdint.h>

#include <pbl/drivers/charger/picco.h>
#include <pbl/kernel/delay.h>
#include <pbl/kernel/irq.h>
#include <pbl/kernel/mmio.h>
#include <pbl/kernel/mutex.h>
#include <pbl/shell/shell.h>
#include <pbl/util/bits.h>
#include <pbl/util/math.h>

#define EFUSE_BLOCK2  0x6000705cU
#define EFUSE_RS_ERR0 0x600071c0U
#define SENS_BASE     0x60008800U
#define READER        (SENS_BASE + 0x00U)
#define MEAS          (SENS_BASE + 0x0cU)
#define MUX           (SENS_BASE + 0x10U)
#define ATTEN         (SENS_BASE + 0x14U)
#define POWER         (SENS_BASE + 0x3cU)
#define STATUS        (SENS_BASE + 0x40U)
#define CLOCKS        (SENS_BASE + 0x104U)
#define SENS_DATE     (SENS_BASE + 0x1fcU)
#define GPIO_ENABLE   0x60004020U
#define GPIO1_MUX     0x60009008U
#define RTC_PAD1      0x60008488U
#define ANA_CONFIG    0x6000e044U
#define ANA_CONFIG2   0x6000e048U
#define ADC_START     PBL_BIT(17)
#define ADC_DONE      PBL_BIT(16)
#define ADC_BUSY      PBL_GENMASK(29, 22)
#define ADC_CLOCKS    (PBL_BIT(31) | PBL_BIT(30))
#define ADC_POWER     PBL_GENMASK(30, 29)

static struct pbl_mutex s_lock = PBL_MUTEX_INITIALIZER;

// ESP-IDF esp_efuse_rtc_calib.c. At attenuation 3 the offset accumulates all four
// differences in BLK2[174:149]. BLK2[232:225] records the code at 850 mV minus 900.
static int prv_factory(uint16_t *offset, uint16_t *ref) {
  uint32_t word4 = pbl_readl(EFUSE_BLOCK2 + 16);
  if ((word4 & 3U) != 1 || (pbl_readl(EFUSE_RS_ERR0) & PBL_BIT(7))) {
    return -ENODATA;
  }
  uint32_t diff = (word4 >> 21) | (pbl_readl(EFUSE_BLOCK2 + 20) << 11);
  *offset = 1850 + 90 + 70 + (diff & 255) + ((diff >> 8) & 63) + ((diff >> 14) & 63) +
            ((diff >> 20) & 63);
  *ref = 900 + ((pbl_readl(EFUSE_BLOCK2 + 28) >> 1) & 255);
  return 0;
}

// ESP-IDF esp_adc/esp32s3/curve_fitting_coefficients.c, ADC1 attenuation 3.
// Match the integer truncation of each term. The constant term truncates to zero.
static int prv_voltage(uint16_t raw, uint16_t ref) {
  uint64_t mv = ((uint64_t)raw * (65536U * 850U / ref)) >> 16;
  if (mv > 3000) {
    return 6000; // Preserve a high outlier for the median without overflowing the polynomial.
  }
  int error = -(int)(mv * 644334888647536ULL / 10000000000000000ULL) +
              (int)(mv * mv * 1297891447611ULL / 10000000000000000ULL) -
              (int)(mv * mv * mv * 70769718ULL / 1000000000000000ULL) +
              (int)(mv * mv * mv * mv * 13515ULL / 1000000000000000ULL);
  return 2 * ((int)mv - error);
}

// The S3's internal analog bus is separate from the board's external charger I2C bus.
// ROM entry points from esp32s3.rom.ld, fields from regi2c_saradc.h.
typedef uint8_t (*ReadField)(uint8_t, uint8_t, uint8_t, uint8_t, uint8_t);
typedef void (*WriteField)(uint8_t, uint8_t, uint8_t, uint8_t, uint8_t, uint8_t);
static const ReadField s_read = (ReadField)0x40005d54U;
static const WriteField s_write = (WriteField)0x40005d6cU;

static uint16_t prv_read_trim(void) {
  return ((uint16_t)s_read(0x69, 1, 2, 6, 4) << 12) | ((uint16_t)s_read(0x69, 1, 1, 3, 0) << 8) |
         s_read(0x69, 1, 0, 7, 0);
}

static void prv_write_trim(uint16_t trim) {
  s_write(0x69, 1, 2, 6, 4, trim >> 12);
  s_write(0x69, 1, 1, 3, 0, (trim >> 8) & 15);
  s_write(0x69, 1, 0, 7, 0, trim & 255);
}

static int prv_sample(uint16_t *raw) {
  int ret = PBL_POLL_BUSY_US(!(pbl_readl(STATUS) & ADC_BUSY), 1U, 1000U);
  if (ret) {
    return ret;
  }
  pbl_modifyl(ADC_START, 0, MEAS);
  pbl_modifyl(0, ADC_START, MEAS);
  ret = PBL_POLL_BUSY_US(pbl_readl(MEAS) & ADC_DONE, 1U, 1000U);
  *raw = pbl_readl(MEAS) & 0xffff;
  return ret;
}

static int prv_measure(uint16_t offset, uint16_t raw[3]) {
  if (!(pbl_readl(SENS_DATE) & 0x0fffffffU)) {
    return -ENODEV;
  }
  // A completed conversion can leave START latched alongside DONE.
  const uint32_t meas = pbl_readl(MEAS);
  if ((pbl_readl(GPIO_ENABLE) & PBL_BIT(1)) || (pbl_readl(STATUS) & ADC_BUSY) ||
      (pbl_readl(MUX) & PBL_BIT(31)) || ((meas & ADC_START) && !(meas & ADC_DONE))) {
    return -EBUSY;
  }

  // Save the ADC and pad configuration, touching only the shared bits we need.
  const uint32_t clocks = pbl_readl(CLOCKS) & ADC_CLOCKS;
  pbl_modifyl(0, ADC_CLOCKS, CLOCKS);
  const uint32_t pad = pbl_readl(RTC_PAD1);
  const uint32_t io = pbl_readl(GPIO1_MUX);
  const uint32_t power = pbl_readl(POWER) & ADC_POWER;
  const uint32_t reader = pbl_readl(READER);
  const uint32_t atten = pbl_readl(ATTEN) & 3U;
  const uint32_t analog = pbl_readl(ANA_CONFIG) & PBL_BIT(18);
  const uint32_t analog2 = pbl_readl(ANA_CONFIG2) & PBL_BIT(16);

  // GPIO function, floating with digital input disabled. Use the RTC ADC controller.
  pbl_modifyl(PBL_BIT(19) | PBL_GENMASK(28, 27), 0, RTC_PAD1);
  pbl_modifyl(PBL_GENMASK(14, 12) | PBL_GENMASK(9, 7), PBL_BIT(12), GPIO1_MUX);
  pbl_modifyl(PBL_BIT(18), 0, ANA_CONFIG);
  pbl_modifyl(0, PBL_BIT(16), ANA_CONFIG2);
  pbl_modifyl(0, ADC_POWER, POWER);
  pbl_modifyl(PBL_BIT(28) | 255U, 1, READER);
  pbl_modifyl(0, 3, ATTEN);
  pbl_writel(PBL_BIT(31) | PBL_BIT(19) | PBL_BIT(18), MEAS);

  pbl_irq_lock();
  const uint16_t saved = prv_read_trim();
  const uint16_t trim = (4U << 12) | offset;
  prv_write_trim(trim);
  int ret = prv_read_trim() == trim ? 0 : -EIO;
  pbl_irq_unlock();
  for (int i = 0; i < 3 && !ret; i++) {
    ret = prv_sample(&raw[i]);
  }
  pbl_writel(meas, MEAS);
  pbl_irq_lock();
  prv_write_trim(saved);
  pbl_irq_unlock();
  pbl_modifyl(3U, atten, ATTEN);
  pbl_writel(reader, READER);
  pbl_modifyl(ADC_POWER, power, POWER);
  pbl_modifyl(PBL_BIT(16), analog2, ANA_CONFIG2);
  pbl_modifyl(PBL_BIT(18), analog, ANA_CONFIG);
  pbl_writel(io, GPIO1_MUX);
  pbl_writel(pad, RTC_PAD1);
  pbl_modifyl(ADC_CLOCKS, clocks, CLOCKS);
  return ret;
}

static int prv_read_voltage(int32_t *result, uint16_t raw[3], uint16_t *ref) {
  uint16_t offset;
  int ret = prv_factory(&offset, ref);
  if (ret)
    return ret;
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  ret = prv_measure(offset, raw);
  pbl_mutex_unlock(&s_lock);
  if (ret)
    return ret;
  int mv[3];
  for (int i = 0; i < 3; i++) {
    mv[i] = prv_voltage(raw[i], *ref);
  }
  // Median of three calibrated readings. Reject an invalid median.
  int a = PBL_MIN(mv[0], mv[1]), b = PBL_MAX(mv[0], mv[1]);
  int median = PBL_MAX(a, PBL_MIN(b, mv[2]));
  if (median < 2500 || median > 4500) {
    return -ERANGE;
  }
  *result = median;
  return 0;
}

int picco_read_battery_mv(int32_t *mv) {
  uint16_t raw[3], ref;
  return prv_read_voltage(mv, raw, &ref);
}

#ifdef CONFIG_SHELL
static int prv_voltage_cmd(const struct pbl_shell *sh, size_t argc, char **argv) {
  uint16_t raw[3], ref;
  int32_t mv;
  int ret = prv_read_voltage(&mv, raw, &ref);
  if (ret) {
    pbl_shell_error(sh, "Battery voltage unavailable (%d)", ret);
    return ret;
  }
  pbl_shell_print(sh, "ADC1_CH0 raw %u %u %u, calibration %u at 850 mV", (unsigned)raw[0],
                  (unsigned)raw[1], (unsigned)raw[2], (unsigned)ref);
  pbl_shell_print(sh, "Battery %d mV", (int)mv);
  return 0;
}
PBL_SHELL_CMD_REGISTER(picco_mv, nullptr, "Read Picco battery voltage via ADC1", prv_voltage_cmd);
#endif
