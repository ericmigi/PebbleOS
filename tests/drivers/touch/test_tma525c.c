/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <errno.h>
#include <string.h>

#include <pbl/drivers/gpio.h>
#include <pbl/drivers/i2c.h>
#include <pbl/drivers/intc.h>
#include <pbl/drivers/touch.h>
#include <pbl/input/input.h>
#include <pbl/util/byteorder.h>

#include <clar.h>
#include <fake_touch_work.h>

extern const struct pbl_touch test_panel;
static pbl_intc_handler_t s_irq;
static void *s_irq_arg;
static uint8_t s_report[128];
static int s_reads;
static bool s_nack;
static unsigned s_commands;
static unsigned s_samples;
static struct pbl_touch_sample s_last;

uint64_t pbl_uptime_ms(void) {
  static uint64_t now;
  return now++;
}

int pbl_intc_request(const struct pbl_irq_spec *spec, pbl_intc_handler_t handler, void *arg) {
  s_irq = handler;
  s_irq_arg = arg;
  return 0;
}

int pbl_intc_enable(const struct pbl_irq_spec *spec) {
  return 0;
}

int pbl_intc_free(const struct pbl_irq_spec *spec) {
  return 0;
}

int pbl_gpio_configure(const struct pbl_gpio *gpio, uint32_t flags) {
  cl_assert_equal_i(flags, gpio->pin == 11 ? PBL_GPIO_INPUT : PBL_GPIO_OUTPUT_INACTIVE);
  return 0;
}

int pbl_gpio_set(const struct pbl_gpio *gpio, bool active) {
  cl_assert_equal_i(gpio->pin, 10);
  return 0;
}

int pbl_gpio_get(const struct pbl_gpio *gpio) {
  cl_assert_equal_i(gpio->pin, 11);
  return s_report[0] != 0;
}

int pbl_i2c_transfer(const struct pbl_i2c_dev *dev, struct pbl_i2c_msg *msg, uint8_t count) {
  cl_assert_equal_i(dev->addr, 0x24);
  cl_assert_equal_i(count, 1);
  if (msg->flags == PBL_I2C_MSG_READ) {
    ++s_reads;
    if (s_nack) {
      s_nack = false;
      return -EIO;
    }
    cl_assert(msg->len == 2 || msg->len == s_report[0]);
    cl_assert(msg->len <= sizeof(s_report));
    memcpy(msg->buf, s_report, msg->len);
    if (msg->len != 2) {
      memset(s_report, 0, sizeof(s_report));
    }
    return 0;
  }
  cl_assert_equal_i(msg->flags, PBL_I2C_MSG_WRITE);
  switch (s_commands++) {
    case 0: {
      const uint8_t descriptor[] = {1, 0};
      cl_assert_equal_i(msg->len, sizeof(descriptor));
      cl_assert_equal_m(msg->buf, descriptor, sizeof(descriptor));
      s_report[0] = 32;
      s_report[2] = 0xff;
      break;
    }
    case 1: {
      const uint8_t launch[] = {4, 0, 11, 0, 0x40, 0, 1, 0x3b, 0, 0, 0x20, 0xc7, 0x17};
      cl_assert_equal_i(msg->len, sizeof(launch));
      cl_assert_equal_m(msg->buf, launch, sizeof(launch));
      s_report[0] = 5;
      s_report[2] = 0x1f;
      s_report[4] = 0x3b;
      break;
    }
    case 2: {
      const uint8_t wake[] = {5, 0, 0, 8};
      cl_assert_equal_i(msg->len, sizeof(wake));
      cl_assert_equal_m(msg->buf, wake, sizeof(wake));
      s_report[0] = 5;
      s_report[2] = 0xf0;
      s_report[4] = 8;
      break;
    }
    default:
      cl_fail("unexpected PIP command");
  }
  return 0;
}

static void prv_input(const struct pbl_input_event *event, void *data) {
  if (event->sync && event->type == PBL_INPUT_EV_ABS) {
    pbl_touch_get_last(&test_panel, &s_last);
    s_samples++;
  }
}
PBL_INPUT_CALLBACK_DEFINE(prv_input, nullptr);

static void prv_finger(unsigned index, uint8_t id, uint16_t x, uint16_t y) {
  s_report[0] = 7 + (index + 1) * 10;
  s_report[2] = 1;
  s_report[5] = index + 1;
  uint8_t *rec = s_report + 7 + index * 10;
  rec[1] = id;
  pbl_put_le16(x, rec + 2);
  pbl_put_le16(y, rec + 4);
}

void test_tma525c__initialize(void) {
  cl_assert_equal_i(pbl_device_init(&test_panel.dev), 0);
  cl_assert_equal_i(s_commands, 3);
  cl_assert_equal_i(pbl_touch_enable(&test_panel), 0);
  s_reads = 0;
  s_samples = 0;
}

void test_tma525c__cleanup(void) {
  cl_assert_equal_i(pbl_touch_disable(&test_panel), 0);
  cl_assert(fake_work_get_next() == nullptr);
}

void test_tma525c__portrait_and_rollover(void) {
  prv_finger(0, 7, 100, 200);
  s_irq(s_irq_arg);
  cl_assert_equal_i(s_reads, 2);
  cl_assert(s_last.down);
  cl_assert_equal_i(s_last.x, 380);
  cl_assert_equal_i(s_last.y, 600);

  prv_finger(0, 31, 0, 800);
  prv_finger(1, 7, 104, 215);
  s_irq(s_irq_arg);
  cl_assert_equal_i(s_samples, 3);
  cl_assert(s_last.down);
  cl_assert_equal_i(s_last.x, 479);
  cl_assert_equal_i(s_last.y, 0);

  prv_finger(0, 7, 110, 220);
  prv_finger(1, 31 | (3 << 5), 0, 800);
  s_irq(s_irq_arg);
  cl_assert(!s_last.down);
  cl_assert_equal_i(s_samples, 4);
  prv_finger(0, 7, 112, 224);
  s_irq(s_irq_arg);
  cl_assert_equal_i(s_samples, 4);
  prv_finger(0, 7 | (3 << 5), 112, 224);
  s_irq(s_irq_arg);
  cl_assert_equal_i(s_samples, 4);
}

void test_tma525c__malformed_frame_preserves_contact(void) {
  prv_finger(0, 0, 20, 50);
  s_irq(s_irq_arg);
  prv_finger(0, 0, 80, 90);
  s_report[5] = 2;
  s_irq(s_irq_arg);
  prv_finger(0, 1, 481, 50);
  s_irq(s_irq_arg);
  prv_finger(0, 2, 10, 10);
  prv_finger(1, 2, 20, 20);
  s_irq(s_irq_arg);
  cl_assert_equal_i(s_samples, 1);
  cl_assert(s_last.down);
  s_report[0] = 7;
  s_report[2] = 1;
  s_irq(s_irq_arg);
  cl_assert_equal_i(s_samples, 2);
  cl_assert(!s_last.down);
}

void test_tma525c__retry_and_stale_release(void) {
  prv_finger(0, 3, 480, 0);
  s_nack = true;
  s_irq(s_irq_arg);
  cl_assert_equal_i(s_samples, 0);
  fake_work_fire(fake_work_get_next());
  cl_assert(s_last.down);
  cl_assert_equal_i(s_last.x, 0);
  cl_assert_equal_i(s_last.y, 799);
  cl_assert(fake_work_timeout_ms(fake_work_get_next()) >= 3000);
  fake_work_fire(fake_work_get_next());
  cl_assert(!s_last.down);
  cl_assert_equal_i(s_samples, 2);
}

void test_tma525c__fresh_edge_cancels_pending_retry(void) {
  s_report[0] = 7;
  s_report[2] = 1;
  s_nack = true;
  s_irq(s_irq_arg);
  cl_assert(fake_work_get_next() != nullptr);
  s_irq(s_irq_arg);
  cl_assert(fake_work_get_next() == nullptr);
}

void test_tma525c__oversized_report_limits_bus_retries(void) {
  s_report[0] = 129;
  s_irq(s_irq_arg);
  for (int i = 0; i < 4; ++i) {
    cl_assert(fake_work_get_next() != nullptr);
    fake_work_fire(fake_work_get_next());
  }
  cl_assert(fake_work_get_next() == nullptr);
  cl_assert_equal_i(s_reads, 5);
  cl_assert_equal_i(s_samples, 0);

  // A transient error on the next IRQ must not strand the new contact.
  prv_finger(0, 7, 100, 200);
  s_nack = true;
  s_irq(s_irq_arg);
  cl_assert(fake_work_get_next() != nullptr);
  fake_work_fire(fake_work_get_next());
  cl_assert(s_last.down);
  s_report[0] = 7;
  s_report[2] = 1;
  s_irq(s_irq_arg);
  cl_assert(!s_last.down);
}
