/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-FileCopyrightText: 2026 Core Devices LLC
 *
 * SPDX-License-Identifier: Apache-2.0
 */

// ESP32 PHY bring-up and hooks called by libphy.a and librtc.a, derived from
// ESP-IDF 5.5.5 components/esp_phy/src/phy_init.c and periph_ctrl.c.

#include "phy.h"
#include "phy_init_data.h"

#include <stdarg.h>
#include <stdio.h>

#include <pbl/kernel/assert.h>
#include <pbl/kernel/irq.h>
#include <pbl/kernel/malloc.h>
#include <pbl/kernel/mmio.h>
#include <pbl/logging/logging.h>
#include <pbl/util/bits.h>

#include <esp32c3_bt.h>

PBL_LOG_MODULE_DECLARE(espressif_bt, CONFIG_ESP32C3_BT_LOG_LEVEL);

#define DR_REG_DPORT_BASE    0x3ff00000U
#define DR_REG_RTCCNTL_BASE  0x3ff48000U

#define DPORT_WIFI_CLK_EN_REG           (DR_REG_DPORT_BASE + 0x0ccU)
#define DPORT_WIFI_CLK_WIFI_EN_M        0x00000406U
#define DPORT_WIFI_CLK_BT_EN_M          (0x61U << 11)
#define DPORT_WIFI_CLK_WIFI_BT_COMMON_M 0x000003c9U
#define DPORT_WIFI_CLK_RNG_EN           PBL_BIT(15)

#define DPORT_CORE_RST_EN_REG (DR_REG_DPORT_BASE + 0x0d0U)
#define DPORT_WIFIBB_RST      PBL_BIT(0)
#define DPORT_WIFIMAC_RST     PBL_BIT(2)
#define DPORT_BTBB_RST        PBL_BIT(3)
#define DPORT_BTMAC_RST       PBL_BIT(4)
#define DPORT_RW_BTMAC_RST    PBL_BIT(9)
#define DPORT_RW_BTLP_RST     PBL_BIT(10)

#define MODEM_RESET_FIELD_WHEN_PU \
  (DPORT_WIFIBB_RST | DPORT_WIFIMAC_RST | DPORT_BTBB_RST | DPORT_BTMAC_RST | DPORT_RW_BTMAC_RST)
#define BT_MODULE_RST_MASK (DPORT_BTBB_RST | DPORT_BTMAC_RST | DPORT_RW_BTMAC_RST | DPORT_RW_BTLP_RST)

#define RTC_CNTL_DIG_PWC_REG    (DR_REG_RTCCNTL_BASE + 0x84U)
#define RTC_CNTL_WIFI_FORCE_PD  PBL_BIT(17)
#define RTC_CNTL_DIG_ISO_REG    (DR_REG_RTCCNTL_BASE + 0x88U)
#define RTC_CNTL_WIFI_FORCE_ISO PBL_BIT(28)

extern void ets_delay_us(uint32_t us);
extern void phy_init_param_set(uint8_t param);
extern void phy_wakeup_init(void);
extern void phy_close_rf(void);
extern void coex_bt_high_prio(void);

// Single-core PRO CPU only (APP CPU stays in reset): direct DPORT reads are safe.
uint32_t esp_dport_access_reg_read(uint32_t reg) {
  return pbl_readl(reg);
}

int rtc_get_xtal(void) {
  return 40;
}

uint32_t phy_enter_critical(void) {
  pbl_irq_lock();
  return 0;
}

void phy_exit_critical(uint32_t level) {
  (void)level;
  pbl_irq_unlock();
}

#define VPRINTF_STACK_BUFFER_SIZE 80

int phy_printf(const char *format, ...) {
  char temp[VPRINTF_STACK_BUFFER_SIZE];
  va_list arg;
  int len;
  int i;

  va_start(arg, format);
  len = vsnprintf(temp, sizeof(temp) - 1, format, arg);
  va_end(arg);
  temp[sizeof(temp) - 1] = 0;
  i = len < 0 ? -1 : (len < (int)sizeof(temp) - 1 ? len : (int)sizeof(temp) - 1) - 1;
  for (; i >= 0; --i) {
    if (temp[i] != '\n' && temp[i] != '\r' && temp[i] != ' ') {
      break;
    }
    temp[i] = 0;
  }
  if (i > 0) {
    PBL_LOG_INFO("phy: %s", temp);
  }
  return len;
}

static uint8_t s_common_ref;
static uint8_t s_wifi_ref;
static uint8_t s_rng_ref;
static uint8_t s_bt_ref;

static void wifi_bt_common_module_enable(void) {
  pbl_irq_lock();
  if (s_common_ref++ == 0) {
    pbl_modifyl(0, DPORT_WIFI_CLK_WIFI_BT_COMMON_M, DPORT_WIFI_CLK_EN_REG);
  }
  pbl_irq_unlock();
}

static void wifi_bt_common_module_disable(void) {
  pbl_irq_lock();
  if (s_common_ref > 0 && --s_common_ref == 0) {
    pbl_modifyl(DPORT_WIFI_CLK_WIFI_BT_COMMON_M, 0, DPORT_WIFI_CLK_EN_REG);
  }
  pbl_irq_unlock();
}

void periph_bt_module_enable(void) {
  pbl_irq_lock();
  if (s_bt_ref++ == 0) {
    pbl_modifyl(0, DPORT_WIFI_CLK_BT_EN_M, DPORT_WIFI_CLK_EN_REG);
    pbl_modifyl(BT_MODULE_RST_MASK, 0, DPORT_CORE_RST_EN_REG);
  }
  pbl_irq_unlock();
}

void periph_bt_module_reset(void) {
  pbl_irq_lock();
  pbl_modifyl(0, BT_MODULE_RST_MASK, DPORT_CORE_RST_EN_REG);
  pbl_modifyl(BT_MODULE_RST_MASK, 0, DPORT_CORE_RST_EN_REG);
  pbl_irq_unlock();
}

static void periph_bt_module_disable(void) {
  pbl_irq_lock();
  if (s_bt_ref > 0 && --s_bt_ref == 0) {
    pbl_modifyl(DPORT_WIFI_CLK_BT_EN_M, 0, DPORT_WIFI_CLK_EN_REG);
    pbl_modifyl(0, BT_MODULE_RST_MASK, DPORT_CORE_RST_EN_REG);
  }
  pbl_irq_unlock();
}

static void phy_module_enable(void) {
  pbl_irq_lock();
  if (s_rng_ref++ == 0) {
    pbl_modifyl(0, DPORT_WIFI_CLK_RNG_EN, DPORT_WIFI_CLK_EN_REG);
  }
  if (s_wifi_ref++ == 0) {
    pbl_modifyl(0, DPORT_WIFI_CLK_WIFI_EN_M, DPORT_WIFI_CLK_EN_REG);
  }
  pbl_irq_unlock();
  periph_bt_module_enable();
}

static void phy_module_disable(void) {
  periph_bt_module_disable();
  pbl_irq_lock();
  if (s_wifi_ref > 0 && --s_wifi_ref == 0) {
    pbl_modifyl(DPORT_WIFI_CLK_WIFI_EN_M, 0, DPORT_WIFI_CLK_EN_REG);
  }
  if (s_rng_ref > 0) {
    s_rng_ref--;
  }
  pbl_irq_unlock();
}

void esp_wifi_bt_power_domain_on(void) {
  static bool s_on;

  if (s_on) {
    return;
  }
  s_on = true;

  pbl_modifyl(RTC_CNTL_WIFI_FORCE_PD, 0, RTC_CNTL_DIG_PWC_REG);
  ets_delay_us(10);
  wifi_bt_common_module_enable();
  pbl_modifyl(0, MODEM_RESET_FIELD_WHEN_PU, DPORT_CORE_RST_EN_REG);
  pbl_modifyl(MODEM_RESET_FIELD_WHEN_PU, 0, DPORT_CORE_RST_EN_REG);
  pbl_modifyl(RTC_CNTL_WIFI_FORCE_ISO, 0, RTC_CNTL_DIG_ISO_REG);
  wifi_bt_common_module_disable();
}

static esp_phy_modem_t s_phy_modem_flag;
static bool s_is_phy_calibrated;

static void esp_phy_load_cal_and_init(void) {
  char *phy_version = get_phy_version_str();
  PBL_LOG_INFO("phy_version %s", phy_version);

  phy_init_param_set(1);

  esp_phy_calibration_data_t *cal_data = pbl_calloc(1, sizeof(esp_phy_calibration_data_t));
  PBL_ASSERT(cal_data != nullptr, "failed to allocate memory for RF calibration data");

  esp_bt_init_stage(EspBtStage_Calibrate);
  int ret = register_chipv7_phy(&phy_init_data, cal_data, PHY_RF_CAL_FULL);
  PBL_LOG_INFO("RF calibration: %d, data version %02x%02x%02x%02x", ret, cal_data->version[0],
               cal_data->version[1], cal_data->version[2], cal_data->version[3]);

  pbl_free(cal_data);
}

void esp_phy_enable(esp_phy_modem_t modem) {
  if (s_phy_modem_flag == 0) {
    wifi_bt_common_module_enable();
    phy_module_enable();
    if (!s_is_phy_calibrated) {
      esp_phy_load_cal_and_init();
      s_is_phy_calibrated = true;
    } else {
      phy_wakeup_init();
    }
    coex_bt_high_prio();
    phy_module_disable();
  }
  s_phy_modem_flag |= modem;
}

void esp_phy_disable(esp_phy_modem_t modem) {
  if ((s_phy_modem_flag & modem) == 0) {
    return;
  }
  s_phy_modem_flag &= ~modem;
  if (s_phy_modem_flag == 0) {
    phy_close_rf();
    wifi_bt_common_module_disable();
  }
}
