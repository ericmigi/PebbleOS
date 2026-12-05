/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdint.h>

#include <pbl/drivers/adc.h>

/** @cond INTERNAL_HIDDEN */
#define PBL_ADC_ESP32__NUM_CHANNELS 8U
#define PBL_ADC_ESP32__NUM_ATTENS   4U

struct pbl_adc_esp32_state {
  uint8_t configured_mask;
  uint32_t vref_mv;
  uint32_t coeff_a[PBL_ADC_ESP32__NUM_ATTENS];
  uint32_t coeff_b[PBL_ADC_ESP32__NUM_ATTENS];
};

struct pbl_adc_esp32 {
  struct pbl_adc adc;
  uintptr_t base;
  const uint8_t *atten;
  struct pbl_adc_esp32_state *state;
};

extern const struct pbl_adc_ops pbl_adc_esp32_ops;

#define PBL_ADC_ESP32_DEFINE(sym, _name, _base, ...)                                           \
  PBL_ADC_STATE_DEFINE(sym);                                                                   \
  static const uint8_t sym##_atten[PBL_ADC_ESP32__NUM_CHANNELS] = {__VA_ARGS__};               \
  static struct pbl_adc_esp32_state sym##_esp32_state;                                         \
  PBL_DEVICE_INSTANCE(sym, struct pbl_adc_esp32, struct pbl_adc, adc) {                        \
    .adc = PBL_ADC_INIT(sym, _name, nullptr, &pbl_adc_esp32_ops, PBL_ADC_ESP32__NUM_CHANNELS), \
    .base = (_base), .atten = sym##_atten, .state = &sym##_esp32_state,                        \
  }
/** @endcond */
