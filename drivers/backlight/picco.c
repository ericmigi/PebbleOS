/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-FileCopyrightText: 2026 FreeInk */
/* SPDX-License-Identifier: MIT */

/*
 * MIT License
 *
 * Copyright (c) 2026 FreeInk
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#include <math.h>

#include <pbl/devicetree.h>
#include <pbl/drivers/backlight.h>
#include <pbl/drivers/i2c.h>
#include <pbl/kernel/delay.h>
#include <pbl/util/math.h>
#include <pbl/util/misc.h>

struct picco {
  struct pbl_backlight light;
  struct pbl_i2c_dev chip;
};

// FreeInk FrontlightManager (Picco retail firmware calibration). Rows run from cool to
// warm, columns dim to bright. Each entry is cool/warm PWM, then cool/warm current.
static const uint8_t s_levels[10][10][4] = {
  {{1, 0, 24, 0},
   {14, 0, 31, 0},
   {34, 0, 31, 0},
   {55, 0, 31, 0},
   {75, 0, 31, 0},
   {95, 0, 31, 0},
   {116, 0, 31, 0},
   {136, 0, 31, 0},
   {157, 0, 31, 0},
   {177, 0, 31, 0}},
  {{1, 1, 19, 0},
   {10, 3, 31, 1},
   {30, 1, 31, 8},
   {50, 1, 31, 19},
   {71, 8, 31, 31},
   {91, 28, 31, 31},
   {112, 48, 31, 31},
   {132, 69, 31, 31},
   {152, 89, 31, 31},
   {173, 110, 31, 31}},
  {{1, 3, 17, 2},
   {5, 1, 31, 10},
   {25, 1, 31, 22},
   {46, 12, 31, 31},
   {66, 32, 31, 31},
   {86, 53, 31, 31},
   {107, 73, 31, 31},
   {127, 94, 31, 31},
   {148, 114, 31, 31},
   {168, 134, 31, 31}},
  {{1, 2, 14, 7},
   {1, 1, 29, 18},
   {20, 6, 31, 31},
   {40, 27, 31, 31},
   {61, 47, 31, 31},
   {81, 67, 31, 31},
   {101, 88, 31, 31},
   {122, 108, 31, 31},
   {142, 129, 31, 31},
   {162, 149, 31, 31}},
  {{2, 1, 10, 12},
   {1, 1, 23, 26},
   {13, 16, 31, 31},
   {34, 37, 31, 31},
   {54, 57, 31, 31},
   {74, 78, 31, 31},
   {95, 98, 31, 31},
   {115, 118, 31, 31},
   {136, 139, 31, 31},
   {156, 159, 31, 31}},
  {{1, 2, 7, 16},
   {1, 4, 17, 31},
   {5, 24, 31, 31},
   {26, 45, 31, 31},
   {46, 65, 31, 31},
   {66, 86, 31, 31},
   {87, 106, 31, 31},
   {107, 126, 31, 31},
   {128, 147, 31, 31},
   {148, 167, 31, 31}},
  {{3, 1, 3, 21},
   {2, 11, 11, 31},
   {1, 31, 25, 31},
   {15, 51, 31, 31},
   {36, 72, 31, 31},
   {56, 92, 31, 31},
   {76, 113, 31, 31},
   {97, 133, 31, 31},
   {117, 153, 31, 31},
   {138, 174, 31, 31}},
  {{2, 1, 0, 26},
   {2, 16, 5, 31},
   {2, 37, 14, 31},
   {1, 57, 31, 31},
   {21, 77, 31, 31},
   {42, 98, 31, 31},
   {62, 118, 31, 31},
   {82, 138, 31, 31},
   {103, 159, 31, 31},
   {123, 179, 31, 31}},
  {{1, 1, 0, 26},
   {1, 21, 0, 31},
   {1, 41, 4, 31},
   {1, 62, 12, 31},
   {1, 82, 26, 31},
   {17, 102, 31, 31},
   {37, 123, 31, 31},
   {58, 143, 31, 31},
   {78, 164, 31, 31},
   {98, 184, 31, 31}},
  {{0, 5, 0, 31},
   {0, 25, 0, 31},
   {0, 46, 0, 31},
   {0, 66, 0, 31},
   {0, 86, 0, 31},
   {0, 107, 0, 31},
   {0, 127, 0, 31},
   {0, 147, 0, 31},
   {0, 167, 0, 31},
   {0, 184, 0, 31}},
};

static int prv_standby(const struct pbl_i2c_dev *chip) {
  int cool = pbl_i2c_reg_update_byte(chip, 0, 0x14, 0);
  int warm = pbl_i2c_reg_update_byte(chip, 0, 0x0b, 0);
  int sleep = pbl_i2c_reg_update_byte(chip, 0, 0x80, 0x80);
  return cool ? cool : (warm ? warm : sleep);
}

static int prv_wake(const struct pbl_i2c_dev *chip) {
  int ret = pbl_i2c_reg_update_byte(chip, 0, 0x80, 0);
  if (ret) {
    return ret;
  }
  pbl_sleep_ms(2);
  ret = pbl_i2c_reg_write_byte(chip, 0x50, 3);
  if (!ret) {
    ret = pbl_i2c_reg_update_byte(chip, 1, 7, 0);
  }
  if (!ret) {
    ret = pbl_i2c_reg_write_byte(chip, 2, 0x38);
  }
  return ret;
}

static int prv_program(const struct pbl_i2c_dev *chip, uint8_t brightness, uint32_t color) {
  // Same brightness curve and bilinear interpolation as FreeInk.
  const float level = (brightness - 1) / 99.0f;
  const float step = 9 * level * sqrtf(level);
  const unsigned warm_blue = BACKLIGHT_COLOR_WARM_WHITE & 255;
  const unsigned blue = PBL_MAX(warm_blue, color & 255);
  const float warmth = 9.0f * (255 - blue) / (255 - warm_blue);
  const int b = PBL_MIN((int)step, 8);
  const int w = PBL_MIN((int)warmth, 8);
  const float dx = step - b, dy = warmth - w;
  uint8_t values[4];
  for (int i = 0; i < 4; i++) {
    const float lo = (1 - dx) * s_levels[w][b][i] + dx * s_levels[w][b + 1][i];
    const float hi = (1 - dx) * s_levels[w + 1][b][i] + dx * s_levels[w + 1][b + 1][i];
    values[i] = (uint8_t)((1 - dy) * lo + dy * hi + 0.5f);
  }
  // Avoid switching an emitter off partway through the temperature range.
  const uint8_t cool = blue > warm_blue ? PBL_MAX(values[0], 1) : 0;
  const uint8_t warm = blue < 255 ? PBL_MAX(values[1], 1) : 0;
  int ret = pbl_i2c_reg_write_byte(chip, 3, cool);
  if (!ret) {
    ret = pbl_i2c_reg_write_byte(chip, 4, warm);
  }
  if (!ret) {
    ret = pbl_i2c_reg_update_byte(chip, 5, 0x1f, values[2]);
  }
  if (!ret) {
    ret = pbl_i2c_reg_update_byte(chip, 6, 0x1f, values[3]);
  }
  if (!ret) {
    ret = pbl_i2c_reg_update_byte(chip, 0, 0x14, cool ? 0x04 : 0);
  }
  if (!ret) {
    ret = pbl_i2c_reg_update_byte(chip, 0, 0x0b, warm ? 0x02 : 0);
  }
  return ret;
}

static const struct pbl_i2c_dev *prv_chip(const struct pbl_backlight *light) {
  const struct picco *dev = PBL_CONTAINER_OF(light, const struct picco, light);
  return &dev->chip;
}

static int prv_init(const struct pbl_backlight *light) {
  const struct pbl_i2c_dev *chip = prv_chip(light);
  uint8_t mode;
  int ret = pbl_i2c_reg_read_byte(chip, 0, &mode);
  return ret ? ret : prv_standby(chip);
}

static int prv_apply(const struct pbl_backlight *light, uint8_t brightness, uint32_t color) {
  const struct pbl_i2c_dev *chip = prv_chip(light);
  const bool on = light->state->brightness && light->state->color;
  if (!brightness || !color) {
    return on ? prv_standby(chip) : 0;
  }
  int ret = on ? 0 : prv_wake(chip);
  if (!ret) {
    ret = prv_program(chip, brightness, color);
  }
  if (ret && !on) {
    prv_standby(chip);
  }
  return ret;
}

static int prv_brightness(const struct pbl_backlight *light, uint8_t brightness) {
  return prv_apply(light, brightness, light->state->color);
}

static int prv_color(const struct pbl_backlight *light, uint32_t color) {
  return color == light->state->color ? 0 : prv_apply(light, light->state->brightness, color);
}

static const struct pbl_backlight_ops s_ops = {
  .init = prv_init, .set_brightness = prv_brightness, .set_color = prv_color
};

#define PICCO_LIGHT_DEFINE(sym, bus, addr)                               \
  PBL_BACKLIGHT_STATE_DEFINE(sym);                                       \
  PBL_DEVICE_INSTANCE(sym, struct picco, struct pbl_backlight, light) {  \
    .light = PBL_BACKLIGHT_INIT(sym, "frontlight", &(bus)->dev, &s_ops), \
    .chip = PBL_I2C_DEV(bus, addr),                                      \
  }

#include PBL_DT_INSTANCES(boox_picco_frontlight)
