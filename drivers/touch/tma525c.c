/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

// Picco TMA525C. PIP report format, reset timing and orientation from FreeInk's InputManager.
#include <errno.h>

#include <pbl/devicetree.h>
#include <pbl/drivers/gpio.h>
#include <pbl/drivers/i2c.h>
#include <pbl/drivers/intc.h>
#include <pbl/drivers/touch.h>
#include <pbl/kernel/delay.h>
#include <pbl/kernel/time.h>
#include <pbl/kernel/work.h>
#include <pbl/logging/logging.h>
#include <pbl/util/byteorder.h>
#include <pbl/util/math.h>
#include <pbl/util/misc.h>

PBL_LOG_MODULE_DECLARE(driver_touch, CONFIG_DRIVER_TOUCH_LOG_LEVEL);

#define PIP_MAX_REPORT 128U
#define PIP_HEADER     7U
#define PIP_CONTACT    10U
#define PIP_TOUCH      0x01
#define PIP_APP        0xf7
#define PIP_BOOTLOADER 0xff
#define PIP_STALE_MS   3000U

struct tma525c {
  struct pbl_touch touch;
  struct pbl_i2c_dev i2c;
  struct pbl_irq_spec irq;
  struct pbl_gpio ready;
  struct pbl_gpio reset;
  struct tma525c_state *state;
};

struct tma525c_state {
  const struct tma525c *dev;
  struct pbl_work read;
  struct pbl_delayed_work retry;
  struct pbl_delayed_work stale;
  uint32_t contacts;
  uint8_t active_id;
  uint8_t errors;
  bool down;
  uint16_t x, y;
};

// The two-byte prefix is a peek. The next read starts again at the length field.
static int prv_read_report(const struct tma525c *dev, uint8_t *buf) {
  int ret = pbl_i2c_read(&dev->i2c, buf, 2);
  if (ret) {
    return ret;
  }
  const uint16_t len = pbl_get_le16(buf);
  if (!len) {
    return 0;
  }
  if (len < 2 || len > PIP_MAX_REPORT) {
    return -EMSGSIZE;
  }
  ret = pbl_i2c_read(&dev->i2c, buf, len);
  if (ret) {
    return ret;
  }
  return pbl_get_le16(buf) == len ? len : -EIO;
}

static int prv_wait_report(const struct tma525c *dev, uint8_t *buf, uint64_t deadline) {
  while (pbl_uptime_ms() < deadline) {
    const int ready = pbl_gpio_get(&dev->ready);
    if (ready != 0) {
      return ready < 0 ? ready : prv_read_report(dev, buf);
    }
    pbl_sleep_ms(1);
  }
  return -ETIMEDOUT;
}

static int prv_start(const struct tma525c *dev) {
  uint8_t buf[PIP_MAX_REPORT];
  for (int i = 0; i < 4 && pbl_gpio_get(&dev->ready) > 0; ++i) {
    pbl_sleep_ms(100);
    (void)prv_read_report(dev, buf);
  }

  static const uint8_t descriptor[] = {1, 0};
  uint8_t mode = 0;
  for (int i = 0; i < 3 && !mode; ++i) {
    if (pbl_i2c_write(&dev->i2c, descriptor, sizeof(descriptor))) {
      pbl_sleep_ms(120);
    } else if (prv_wait_report(dev, buf, pbl_uptime_ms() + 500) >= 3) {
      mode = buf[2];
    }
  }
  if (mode == PIP_BOOTLOADER) {
    // Launch the installed application (0x3b, no payload, CRC-16/CCITT-FALSE 0xc720).
    static const uint8_t launch[] = {4, 0, 11, 0, 0x40, 0, 1, 0x3b, 0, 0, 0x20, 0xc7, 0x17};
    int ret = pbl_i2c_write(&dev->i2c, launch, sizeof(launch));
    if (ret) {
      return ret;
    }
    ret = prv_wait_report(dev, buf, pbl_uptime_ms() + 500);
    if (ret < 0) {
      return ret;
    }
  } else if (mode != PIP_APP) {
    return -ENODEV;
  }

  static const uint8_t wake[] = {5, 0, 0, 8};
  int ret = pbl_i2c_write(&dev->i2c, wake, sizeof(wake));
  if (ret) {
    return ret;
  }
  // Ignore interleaved touch reports during startup. Some panels omit the power reply.
  const uint64_t deadline = pbl_uptime_ms() + 500;
  for (int i = 0; i < 8; ++i) {
    int len = prv_wait_report(dev, buf, deadline);
    if (len < 0) {
      break;
    }
    if (len >= 5 && buf[2] == 0xf0 && !(buf[3] & 3) && (buf[4] & 15) == 8) {
      return 0;
    }
  }
  PBL_LOG_WRN("TMA525C wake not acknowledged");
  return 0;
}

static void prv_release(struct tma525c_state *s) {
  if (s->down && pbl_touch_is_enabled(&s->dev->touch)) {
    pbl_touch_report(&s->dev->touch, false, s->x, s->y);
  }
  s->down = false;
}

static void prv_stale(struct pbl_work *work) {
  struct tma525c_state *s = PBL_CONTAINER_OF(work, struct tma525c_state, stale.work);
  prv_release(s);
  s->contacts = 0;
}

static void prv_contacts(struct tma525c_state *s, const uint8_t *buf, size_t len) {
  if (len < PIP_HEADER || buf[2] != PIP_TOUCH) {
    return;
  }
  const unsigned count = buf[5] & 31;
  if (len < PIP_HEADER + count * PIP_CONTACT) {
    return;
  }
  const struct pbl_touch *touch = &s->dev->touch;
  const uint16_t width = touch->props.size_x, height = touch->props.size_y;
  uint32_t live = 0;
  const uint8_t *next = nullptr;
  // Validate the entire frame before emitting anything. Prefer a new finger over a held
  // one for two-thumb typing. A finger still held after rollover must not generate a second tap.
  for (unsigned i = 0; i < count; ++i) {
    const uint8_t *rec = buf + PIP_HEADER + i * PIP_CONTACT;
    if (((rec[1] >> 5) & 3) == 3) {
      continue;
    }
    const uint8_t id = rec[1] & 31;
    const uint32_t bit = 1U << id;
    if ((live & bit) || pbl_get_le16(rec + 2) > width || pbl_get_le16(rec + 4) > height) {
      return;
    }
    live |= bit;
    if (!(s->contacts & bit) || (!next && s->down && s->active_id == id)) {
      next = rec;
    }
  }
  s->contacts = live;
  if (live) {
    pbl_delayed_work_reschedule(&pbl_sys_workq, &s->stale, PBL_MSEC(PIP_STALE_MS));
  } else {
    pbl_delayed_work_cancel(&s->stale);
  }
  if (!pbl_touch_is_enabled(touch)) {
    s->down = false;
    return;
  }
  if (!next || s->active_id != (next[1] & 31)) {
    prv_release(s);
  }
  if (next) {
    // The framebuffer is already in portrait. Clamp the inclusive digitizer endpoints.
    s->x = PBL_MIN(width - pbl_get_le16(next + 2), width - 1);
    s->y = PBL_MIN(height - pbl_get_le16(next + 4), height - 1);
    s->active_id = next[1] & 31;
    s->down = true;
    pbl_touch_report(touch, true, s->x, s->y);
  }
}

static void prv_read(struct pbl_work *work) {
  struct tma525c_state *s = PBL_CONTAINER_OF(work, struct tma525c_state, read);
  uint8_t buf[PIP_MAX_REPORT];
  // A new edge can deliver a report before a scheduled retry fires. Both
  // callbacks run on the same work queue.
  pbl_delayed_work_cancel(&s->retry);
  // INT stays asserted across queued reports. Bound each batch so other bus users can run.
  for (int i = 0; i < 4; ++i) {
    if (pbl_gpio_get(&s->dev->ready) <= 0) {
      s->errors = 0;
      return;
    }
    const int len = prv_read_report(s->dev, buf);
    if (len <= 0) {
      if (s->errors < 4) {
        ++s->errors;
        pbl_delayed_work_schedule(&pbl_sys_workq, &s->retry, PBL_MSEC(5));
      } else {
        // Stop polling. A subsequent IRQ gets a fresh retry budget.
        s->errors = 0;
      }
      return;
    }
    s->errors = 0;
    prv_contacts(s, buf, len);
  }
  if (pbl_gpio_get(&s->dev->ready) > 0) {
    pbl_delayed_work_schedule(&pbl_sys_workq, &s->retry, PBL_MSEC(1));
  }
}

static void prv_irq(void *arg) {
  struct tma525c_state *s = arg;
  pbl_work_submit_boosted(&pbl_sys_workq, &s->read);
}

static void prv_retry(struct pbl_work *work) {
  prv_irq(PBL_CONTAINER_OF(work, struct tma525c_state, retry.work));
}

static int prv_init(const struct pbl_touch *touch) {
  const struct tma525c *dev = PBL_CONTAINER_OF(touch, struct tma525c, touch);
  struct tma525c_state *s = dev->state;
  int ret = pbl_device_init(&dev->irq.intc->dev);
  if (ret) {
    return ret;
  }
  ret = pbl_gpio_configure(&dev->ready, PBL_GPIO_INPUT);
  if (ret) {
    return ret;
  }
  ret = pbl_gpio_configure(&dev->reset, PBL_GPIO_OUTPUT_INACTIVE);
  if (ret) {
    return ret;
  }
  pbl_sleep_ms(1);
  ret = pbl_gpio_set(&dev->reset, true);
  if (ret) {
    return ret;
  }
  pbl_sleep_ms(10);
  ret = pbl_gpio_set(&dev->reset, false);
  if (ret) {
    return ret;
  }
  pbl_sleep_ms(50);
  ret = prv_start(dev);
  if (ret) {
    return ret;
  }
  s->dev = dev;
  pbl_work_init(&s->read, prv_read);
  pbl_delayed_work_init(&s->retry, prv_retry);
  pbl_delayed_work_init(&s->stale, prv_stale);
  ret = pbl_intc_request(&dev->irq, prv_irq, s);
  if (ret) {
    return ret;
  }
  ret = pbl_intc_enable(&dev->irq);
  if (ret) {
    (void)pbl_intc_free(&dev->irq);
    return ret;
  }
  prv_irq(s);
  return 0;
}

// The shared Picco peripheral rail stays on. Drain reports even without subscribers.
static int prv_set_touch(const struct pbl_touch *touch) {
  return 0;
}

static const struct pbl_touch_ops s_ops = {
  .init = prv_init,
  .enable = prv_set_touch,
  .disable = prv_set_touch,
};

#define PBL_TMA525C_DEFINE(sym, bus, address, intr, int_gpio, rst_gpio, width, height)          \
  PBL_TOUCH_STATE_DEFINE(sym);                                                                  \
  static struct tma525c_state sym##_tma525c_state;                                              \
  PBL_DEVICE_INSTANCE(sym, struct tma525c, struct pbl_touch, touch) {                           \
    .touch =                                                                                    \
        PBL_TOUCH_INIT(sym, "tma525c", &(bus)->dev, &s_ops, .size_x = width, .size_y = height), \
    .i2c = PBL_I2C_DEV(bus, address), .irq = intr, .ready = int_gpio, .reset = rst_gpio,        \
    .state = &sym##_tma525c_state,                                                              \
  }

#include PBL_DT_INSTANCES(cypress_tma525c)
