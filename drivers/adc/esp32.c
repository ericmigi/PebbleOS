/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <errno.h>
#include <inttypes.h>

#include <pbl/devicetree.h>
#include <pbl/drivers/adc/esp32.h>
#include <pbl/kernel/delay.h>
#include <pbl/kernel/irq.h>
#include <pbl/kernel/mmio.h>
#include <pbl/logging/logging.h>
#include <pbl/util/bits.h>
#include <pbl/util/misc.h>

#define RTC_IO_BASE 0x3ff48400U
#define EFUSE_BASE  0x3ff5a000U

// SENS registers (relative to esp->base = 0x3ff48800)
#define SENS_SAR_READ_CTRL   0x00U
#define SENS_SAR_MEAS_WAIT1  0x08U
#define SENS_SAR_MEAS_WAIT2  0x0cU
#define SENS_SAR_MEAS_CTRL   0x10U
#define SENS_SAR_START_FORCE 0x2cU
#define SENS_SAR_ATTEN1      0x34U
#define SENS_SAR_SLAVE_ADDR1 0x3cU
#define SENS_SAR_MEAS_START1 0x54U
#define SENS_SAR_TOUCH_CTRL1 0x58U
#define SENS_SAR_MEAS_CTRL2  0xa0U

#define SENS_SAR1_DATA_INV     PBL_BIT(28)
#define SENS_SAR1_DIG_FORCE    PBL_BIT(27)
#define SENS_SAR1_CLK_GATED    PBL_BIT(18)
#define SENS_SAR1_SAMPLE_BIT_M PBL_GENMASK(17, 16)
#define SENS_SAR1_CLK_DIV_M    PBL_GENMASK(7, 0)

#define SENS_FORCE_XPD_SAR_M   PBL_GENMASK(19, 18)
#define SENS_FORCE_XPD_SAR_FSM 0U
#define SENS_FORCE_XPD_SAR_PU  3U
#define SENS_FORCE_XPD_AMP_M   PBL_GENMASK(17, 16)
#define SENS_FORCE_XPD_AMP_PD  2U

#define SENS_SAR1_BIT_WIDTH_M   PBL_GENMASK(1, 0)
#define SENS_MEAS_STATUS_M      PBL_GENMASK(29, 22)
#define SENS_SAR1_EN_PAD_FORCE  PBL_BIT(31)
#define SENS_SAR1_EN_PAD_M      PBL_GENMASK(30, 19)
#define SENS_MEAS1_START_FORCE  PBL_BIT(18)
#define SENS_MEAS1_START_SAR    PBL_BIT(17)
#define SENS_MEAS1_DONE_SAR     PBL_BIT(16)
#define SENS_MEAS1_DATA_M       PBL_GENMASK(11, 0)
#define SENS_HALL_FORCE_M       (PBL_BIT(27) | PBL_BIT(26))
#define SENS_SAR1_DAC_XPD_FSM_M PBL_GENMASK(3, 0)

// RTC_IO registers
#define RTC_GPIO_ENABLE_W1TC (RTC_IO_BASE + 0x14U)
#define RTC_IO_HALL_SENS     (RTC_IO_BASE + 0x78U)
#define RTC_IO_XPD_HALL      PBL_BIT(31)

// eFuse calibration fields (ESP-IDF adc_cali_line_fitting.c)
#define EFUSE_BLK0_RDATA3  (EFUSE_BASE + 0x0cU)
#define EFUSE_BLK0_RDATA4  (EFUSE_BASE + 0x10U)
#define EFUSE_BLK3_RDATA3  (EFUSE_BASE + 0x84U)
#define EFUSE_BLK3_RESERVE PBL_BIT(14)
#define EFUSE_VREF_M       PBL_GENMASK(12, 8)
#define EFUSE_TP_LOW_M     PBL_GENMASK(6, 0)
#define EFUSE_TP_HIGH_M    PBL_GENMASK(15, 7)

#define CONVERT_TIMEOUT_US 1000U
#define NUM_SAMPLES        4U
#define LIN_SCALE          65536U
#define LUT_VREF_LOW       1000U
#define LUT_VREF_HIGH      1200U
#define LUT_STEP           64U
#define LUT_LOW_THRESH     2880U
#define LUT_HIGH_THRESH    (LUT_LOW_THRESH + LUT_STEP)

PBL_LOG_MODULE_DECLARE(driver_adc, CONFIG_DRIVER_ADC_LOG_LEVEL);

// ESP-IDF ADC1 line-fitting constants and 11 dB non-linear tail LUT (mV).
static const uint32_t s_tp_scale[4] = {65504, 86975, 120389, 224310};
static const uint32_t s_tp_offset[4] = {0, 1, 27, 54};
static const uint32_t s_vref_scale[4] = {57431, 76236, 105481, 196602};
static const uint32_t s_vref_offset[4] = {75, 78, 107, 142};

static const uint16_t s_lut_low[20] = {
  2240, 2297, 2352, 2405, 2457, 2512, 2564, 2616, 2664, 2709,
  2754, 2795, 2832, 2868, 2903, 2937, 2969, 3000, 3030, 3060,
};
static const uint16_t s_lut_high[20] = {
  2667, 2706, 2745, 2780, 2813, 2844, 2873, 2901, 2928, 2956,
  2982, 3006, 3032, 3059, 3084, 3110, 3135, 3160, 3184, 3209,
};

struct rtc_pad_desc {
  uint8_t rtcio;
  uint8_t reg_off;
  uint32_t mux_bit;
  uint32_t clear_bits;
};

// ADC1 CH0..CH7 -> GPIO36, 37, 38, 39, 32, 33, 34, 35.
static const struct rtc_pad_desc s_ch_pads[PBL_ADC_ESP32__NUM_CHANNELS] = {
  [0] = {0, 0x7c, PBL_BIT(27), PBL_BIT(19)},
  [1] = {1, 0x7c, PBL_BIT(26), PBL_BIT(14)},
  [2] = {2, 0x7c, PBL_BIT(25), PBL_BIT(9)},
  [3] = {3, 0x7c, PBL_BIT(24), PBL_BIT(4)},
  [4] = {9, 0x8c, PBL_BIT(17), PBL_BIT(5) | PBL_BIT(22) | PBL_BIT(23)},
  [5] = {8, 0x8c, PBL_BIT(18), PBL_BIT(11) | PBL_BIT(27) | PBL_BIT(28)},
  [6] = {4, 0x80, PBL_BIT(29), PBL_BIT(23)},
  [7] = {5, 0x80, PBL_BIT(28), PBL_BIT(18)},
};

static const struct pbl_adc_esp32 *prv_esp(const struct pbl_adc *adc) {
  return PBL_CONTAINER_OF(adc, const struct pbl_adc_esp32, adc);
}

static int32_t prv_decode_signed(uint32_t bits, uint32_t mask, bool twos_compl) {
  const uint32_t sign = ~(mask >> 1) & mask;
  const uint32_t mag = mask >> 1;

  if ((bits & sign) == 0U) {
    return (int32_t)(bits & mag);
  }
  return twos_compl ? (int32_t)(bits | ~mask) : -(int32_t)(bits & mag);
}

static void prv_load_calibration(struct pbl_adc_esp32_state *st) {
  const uint32_t r3 = pbl_readl(EFUSE_BLK0_RDATA3);
  const uint32_t vref_bits = PBL_FIELD_GET(EFUSE_VREF_M, pbl_readl(EFUSE_BLK0_RDATA4));
  const uint32_t tp = pbl_readl(EFUSE_BLK3_RDATA3);
  const uint32_t tp_low = PBL_FIELD_GET(EFUSE_TP_LOW_M, tp);
  const uint32_t tp_high = PBL_FIELD_GET(EFUSE_TP_HIGH_M, tp);

  st->vref_mv = 1100U;
  if (vref_bits != 0U) {
    st->vref_mv = (uint32_t)(1100 + prv_decode_signed(vref_bits, 0x1fU, false) * 7);
  }

  if ((r3 & EFUSE_BLK3_RESERVE) != 0U && tp_low != 0U && tp_high != 0U) {
    const int32_t low = 278 + prv_decode_signed(tp_low, 0x7fU, true) * 4;
    const int32_t high = 3265 + prv_decode_signed(tp_high, 0x1ffU, true) * 4;
    if (high > low) {
      const uint32_t dx = (uint32_t)(high - low);
      const uint32_t dv = 850U - 150U;

      for (uint32_t a = 0U; a < PBL_ADC_ESP32__NUM_ATTENS; a++) {
        st->coeff_a[a] = (dv * s_tp_scale[a] + dx / 2U) / dx;
        st->coeff_b[a] =
            850 - (int32_t)((dv * (uint32_t)high + dx / 2U) / dx) + (int32_t)s_tp_offset[a];
      }
      PBL_LOG_DBG("ADC1 eFuse two-point cal (low=%" PRId32 " high=%" PRId32 ")", low, high);
      return;
    }
  }

  for (uint32_t a = 0U; a < PBL_ADC_ESP32__NUM_ATTENS; a++) {
    st->coeff_a[a] = (st->vref_mv * s_vref_scale[a]) / 4096U;
    st->coeff_b[a] = (int32_t)s_vref_offset[a];
  }
  PBL_LOG_DBG("ADC1 %s vref=%" PRIu32 " mV", vref_bits != 0U ? "eFuse" : "default", st->vref_mv);
}

static uint32_t prv_raw_to_mv(const struct pbl_adc_esp32_state *st, uint8_t atten, uint32_t raw) {
  if (raw > 4095U) {
    raw = 4095U;
  }
  int32_t linear_signed =
      (int32_t)((st->coeff_a[atten] * raw + LIN_SCALE / 2U) / LIN_SCALE) + st->coeff_b[atten];
  const uint32_t linear = linear_signed > 0 ? (uint32_t)linear_signed : 0U;
  if (atten != 3U || raw < LUT_LOW_THRESH) {
    return linear;
  }

  uint32_t i = (raw - LUT_LOW_THRESH) / LUT_STEP;
  if (i >= 19U) {
    i = 18U;
  }
  const int32_t vref = (int32_t)st->vref_mv;
  const int32_t x2 = (int32_t)LUT_VREF_HIGH - vref;
  const int32_t x1 = vref - (int32_t)LUT_VREF_LOW;
  const int32_t y2 = (int32_t)((i + 1U) * LUT_STEP + LUT_LOW_THRESH) - (int32_t)raw;
  const int32_t y1 = (int32_t)raw - (int32_t)(i * LUT_STEP + LUT_LOW_THRESH);
  const int32_t denom = (int32_t)((LUT_VREF_HIGH - LUT_VREF_LOW) * LUT_STEP);
  int32_t lut = s_lut_low[i] * x2 * y2 + s_lut_high[i] * x1 * y2 + s_lut_low[i + 1U] * x2 * y1 +
                s_lut_high[i + 1U] * x1 * y1;
  lut = (lut + denom / 2) / denom;

  if (raw <= LUT_HIGH_THRESH) {
    const uint32_t dx = raw - LUT_LOW_THRESH;
    return (linear * (LUT_STEP - dx) + (uint32_t)lut * dx + LUT_STEP / 2U) / LUT_STEP;
  }
  return (uint32_t)lut;
}

// Configure only the channel actually read so sibling RTC pads (e.g. buttons) stay digital.
static void prv_configure_pad(const struct pbl_adc_esp32 *esp, uint32_t channel) {
  if ((esp->state->configured_mask & PBL_BIT(channel)) != 0U) {
    return;
  }
  const struct rtc_pad_desc *p = &s_ch_pads[channel];

  pbl_irq_lock();
  pbl_writel(PBL_BIT(p->rtcio + 14U), RTC_GPIO_ENABLE_W1TC);
  pbl_modifyl(p->clear_bits, p->mux_bit, RTC_IO_BASE + p->reg_off);
  pbl_irq_unlock();

  esp->state->configured_mask |= (uint8_t)PBL_BIT(channel);
}

static int prv_read_once(const struct pbl_adc_esp32 *esp, uint32_t channel, uint32_t *raw) {
  const uintptr_t base = esp->base;

  if (PBL_POLL_BUSY_US(
          PBL_FIELD_GET(SENS_MEAS_STATUS_M, pbl_readl(base + SENS_SAR_SLAVE_ADDR1)) == 0U, 1U,
          CONVERT_TIMEOUT_US) != 0) {
    return -ETIMEDOUT;
  }

  const uint32_t cmd = SENS_SAR1_EN_PAD_FORCE |
                       PBL_FIELD_PREP(SENS_SAR1_EN_PAD_M, PBL_BIT(channel)) |
                       SENS_MEAS1_START_FORCE;
  pbl_writel(cmd, base + SENS_SAR_MEAS_START1);
  pbl_writel(cmd | SENS_MEAS1_START_SAR, base + SENS_SAR_MEAS_START1);

  if (PBL_POLL_BUSY_US((pbl_readl(base + SENS_SAR_MEAS_START1) & SENS_MEAS1_DONE_SAR) != 0U, 1U,
                       CONVERT_TIMEOUT_US) != 0) {
    return -ETIMEDOUT;
  }

  *raw = pbl_readl(base + SENS_SAR_MEAS_START1) & SENS_MEAS1_DATA_M;
  return 0;
}

static int prv_read(const struct pbl_adc *adc, uint32_t channel, int32_t *microvolt) {
  const struct pbl_adc_esp32 *esp = prv_esp(adc);
  const uintptr_t base = esp->base;
  const uint8_t atten = esp->atten[channel];
  uint32_t sum = 0U;
  int ret = 0;

  prv_configure_pad(esp, channel);

  // Disable ADC1-DAC sync (prevents spurious DAC output on GPIO25/26) and power SAR on.
  pbl_modifyl(SENS_SAR1_DAC_XPD_FSM_M, 0U, base + SENS_SAR_MEAS_CTRL2);
  pbl_modifyl(RTC_IO_XPD_HALL, 0U, RTC_IO_HALL_SENS);
  pbl_modifyl(SENS_FORCE_XPD_SAR_M | SENS_FORCE_XPD_AMP_M,
              PBL_FIELD_PREP(SENS_FORCE_XPD_SAR_M, SENS_FORCE_XPD_SAR_PU) |
                  PBL_FIELD_PREP(SENS_FORCE_XPD_AMP_M, SENS_FORCE_XPD_AMP_PD),
              base + SENS_SAR_MEAS_WAIT2);
  pbl_modifyl(0x3U << (channel * 2U), (uint32_t)atten << (channel * 2U), base + SENS_SAR_ATTEN1);

  for (uint32_t i = 0U; i < NUM_SAMPLES && ret == 0; i++) {
    uint32_t sample = 0U;
    ret = prv_read_once(esp, channel, &sample);
    sum += sample;
  }

  pbl_modifyl(SENS_SAR1_EN_PAD_M | SENS_MEAS1_START_SAR, 0U, base + SENS_SAR_MEAS_START1);
  pbl_modifyl(SENS_FORCE_XPD_SAR_M, PBL_FIELD_PREP(SENS_FORCE_XPD_SAR_M, SENS_FORCE_XPD_SAR_FSM),
              base + SENS_SAR_MEAS_WAIT2);

  if (ret != 0) {
    return ret;
  }

  *microvolt =
      (int32_t)(prv_raw_to_mv(esp->state, atten, (sum + NUM_SAMPLES / 2U) / NUM_SAMPLES) * 1000U);
  return 0;
}

static int prv_init(const struct pbl_adc *adc) {
  const struct pbl_adc_esp32 *esp = prv_esp(adc);
  const uintptr_t base = esp->base;

  for (uint8_t i = 0U; i < PBL_ADC_ESP32__NUM_CHANNELS; i++) {
    if (esp->atten[i] >= PBL_ADC_ESP32__NUM_ATTENS) {
      return -EINVAL;
    }
  }

  // Select RTC controller, 12-bit inverted data, AMP off, Hall off, ADC1-DAC sync off.
  pbl_modifyl(SENS_SAR1_DIG_FORCE | SENS_SAR1_SAMPLE_BIT_M | SENS_SAR1_CLK_DIV_M,
              SENS_SAR1_DATA_INV | SENS_SAR1_CLK_GATED |
                  PBL_FIELD_PREP(SENS_SAR1_SAMPLE_BIT_M, 3U) |
                  PBL_FIELD_PREP(SENS_SAR1_CLK_DIV_M, 2U),
              base + SENS_SAR_READ_CTRL);
  pbl_modifyl(SENS_SAR1_BIT_WIDTH_M, PBL_FIELD_PREP(SENS_SAR1_BIT_WIDTH_M, 3U),
              base + SENS_SAR_START_FORCE);
  pbl_modifyl(0U, SENS_HALL_FORCE_M, base + SENS_SAR_TOUCH_CTRL1);
  pbl_modifyl(SENS_SAR1_DAC_XPD_FSM_M, 0U, base + SENS_SAR_MEAS_CTRL2);
  pbl_modifyl(0x0000ffffU, 0U, base + SENS_SAR_MEAS_CTRL);
  pbl_writel((1U << 16) | 1U, base + SENS_SAR_MEAS_WAIT1);
  pbl_modifyl(SENS_FORCE_XPD_AMP_M | 0x0000ffffU,
              PBL_FIELD_PREP(SENS_FORCE_XPD_AMP_M, SENS_FORCE_XPD_AMP_PD) | 1U,
              base + SENS_SAR_MEAS_WAIT2);

  prv_load_calibration(esp->state);
  return 0;
}

const struct pbl_adc_ops pbl_adc_esp32_ops = {
  .init = prv_init,
  .read = prv_read,
};

#include PBL_DT_INSTANCES(esp_esp32_adc)
