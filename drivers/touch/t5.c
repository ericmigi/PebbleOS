// SPDX-License-Identifier: Apache-2.0
// Poll independently of the display. The touch controller and panel share I2C.
#include "../display/t5/lab/lab.h"

#include <errno.h>
#include <stdatomic.h>
#include <string.h>

#include <pbl/devicetree.h>
#include <pbl/drivers/i2c.h>
#include <pbl/drivers/touch.h>
#include <pbl/input/input.h>
#include <pbl/kernel/delay.h>
#include <pbl/kernel/thread.h>
#include <pbl/shell/shell.h>
#include <pbl/util/math.h>
#include <pbl/util/misc.h>

struct t5_touch {
  struct pbl_touch touch;
  struct pbl_i2c_dev io;
};
static struct pbl_thread s_thread;
PBL_THREAD_STACK_DEFINE(s_stack, 8192);
static atomic_bool s_enabled;
static atomic_uint s_errors, s_reports;
static const struct t5_touch *s_dev;
static int prv_read(unsigned reg, uint8_t *out, int n) {
  uint8_t addr[] = {reg >> 8, reg};
  return pbl_i2c_write_read(&s_dev->io, addr, 2, out, n);
}
static int prv_write(unsigned reg, uint8_t v) {
  uint8_t buf[] = {reg >> 8, reg, v};
  return pbl_i2c_write(&s_dev->io, buf, 3);
}
static unsigned prv_u16(uint8_t *p) {
  return p[0] + 256u * p[1];
}
static int prv_frame(gt911_frame_t *f) {
  uint8_t st, data[40];
  if (prv_read(0x814e, &st, 1))
    return -EIO;
  if (!(st & 128))
    return 0;
  int count = st & 15;
  if (count && count <= 5 && prv_read(0x814f, data, count * 8))
    return -EIO;
  if (prv_write(0x814e, 0) || count > 5)
    return -EIO;
  f->ts_us = pbl_uptime_ms() * 1000;
  f->home_pressed = (st & 16) != 0;
  for (int j = 0; j < count; j++) {
    uint8_t *p = data + 8 * j;
    unsigned x = prv_u16(p + 1), y = prv_u16(p + 3);
    if (x > 540 || y > 960)
      return -EINVAL;
    f->pts[f->count++] = (gt911_point_t){p[0] & 15, PBL_MIN(x, 539u), PBL_MIN(y, 959u)};
  }
  return 1;
}
static int prv_config(uint8_t *v) {
  return prv_read(0x8047, v, 96) || prv_read(0x80a7, v + 96, 90);
}
static atomic_bool s_tune;
// Explicit opt-in only. Never replace a panel's drive matrix with a different unit's.
static int prv_apply(void) {
  uint8_t v[186], old[186], check[186];
  if (prv_config(v) || v[0] != 0x42 || v[185] || prv_u16(v + 1) != 540 || prv_u16(v + 3) != 960 ||
      (v[7] & 0xdf) != 1 || v[8] > 1 || (v[12] != 80 && v[12] != 68 && v[12] != 60) ||
      v[13] != 50 || (v[15] != 0 && v[15] != 15))
    return -EINVAL;
  uint8_t sum = 0;
  for (int i = 0; i < 185; i++)
    sum += v[i];
  if (sum)
    return -EINVAL;
  memcpy(old, v, sizeof v);
  v[7] = 0x21;
  v[8] = 0;
  v[12] = 60;
  v[15] = 0;
  if (!memcmp(v, old, sizeof v))
    return 0;
  for (int i = 0; i < 184; i++)
    v[184] += old[i] - v[i];
  int err = 0;
  for (int i = 0; i < 185 && !err; i++)
    if (v[i] != old[i])
      err = prv_write(0x8047 + i, v[i]);
  if (err || prv_config(check) || memcmp(check, v, sizeof v) || prv_write(0x8100, 1)) {
    for (int i = 0; i < 185; i++)
      if (v[i] != old[i])
        prv_write(0x8047 + i, old[i]);
    return -EIO;
  }
  pbl_sleep_ms(300);
  return prv_config(check) || memcmp(check, v, sizeof v) ? -EIO : 0;
}
static int prv_status(const struct pbl_shell *sh, size_t argc, char **argv) {
  if (!s_dev)
    return -ENODEV;
  if (argc == 2 && !strcmp(argv[1], "tune")) {
    s_tune = true;
    return 0;
  }
  uint8_t v[18];
  if (prv_read(0x8047, v, sizeof v))
    return -EIO;
  pbl_shell_print(
      sh, "GT911 filter=%u debounce=%u press=%u release=%u interval=%u reports=%u errors=%u", v[7],
      v[8], v[12], v[13], v[15] + 5, (unsigned)s_reports, (unsigned)s_errors);
  return 0;
}
PBL_SHELL_CMD_REGISTER(t5gt, nullptr, "GT911 status, tune requests saved lab settings", prv_status);

static void prv_worker(void *unused) {
  const struct pbl_i2c_dev io = PBL_I2C_DEV(s_dev->io.bus, 0x20);
  int id = -1, x = 0, y = 0;
  bool home = false, previous = false, side = false, contact = false;
  uint16_t active = 0;
  unsigned poll = 0;
  for (;;) {
    pbl_sleep_ms(3);
    if (!contact && atomic_exchange(&s_tune, false) && prv_apply())
      ++s_errors;
    if (!(poll++ % 4)) {
      uint8_t v;
      if (!pbl_i2c_reg_read_byte(&io, 1, &v)) {
        bool down = !(v & 4);
        if (down == previous && down != side) {
          side = down;
          if (!t5_button(false, side))
            pbl_input_report_key(PBL_INPUT_KEY_SELECT, side, true);
        }
        previous = down;
      }
    }
    gt911_frame_t f = {0};
    int ret = prv_frame(&f);
    if (ret <= 0) {
      if (ret < 0)
        ++s_errors;
      continue;
    }
    ++s_reports;
    if (home != f.home_pressed) {
      home = f.home_pressed;
      if (!t5_button(true, home))
        pbl_input_report_key(PBL_INPUT_KEY_HOME, home, true);
    }
    if (!contact && !f.count)
      continue;
    contact = f.count > 0;
    if (t5_input(f) || !s_enabled) {
      active = 0;
      id = -1;
      continue;
    }
    // Hand the newest contact to PebbleOS, suppress older fingers until lift.
    uint16_t mask = 0;
    int chosen = -1;
    for (int i = 0; i < f.count; i++) {
      unsigned bit = 1u << f.pts[i].id;
      mask |= bit;
      if (!(active & bit) || (chosen < 0 && f.pts[i].id == id))
        chosen = i;
    }
    active = mask;
    int next = chosen < 0 ? -1 : f.pts[chosen].id;
    if (id != -1 && next != id)
      pbl_touch_report(&s_dev->touch, false, x, y);
    id = next;
    if (id != -1) {
      x = f.pts[chosen].x * 8 / 9;
      y = PBL_MAX(0, f.pts[chosen].y - 60) * 8 / 9;
      pbl_touch_report(&s_dev->touch, true, x, y);
    }
  }
}
static int prv_init(const struct pbl_touch *touch) {
  s_dev = PBL_CONTAINER_OF(touch, struct t5_touch, touch);
  const struct pbl_thread_attr attr = {
    .name = "GT911",
    .entry = prv_worker,
    .privileged = true,
    .prio = CONFIG_KERNEL_SYS_WORKQ_HIGH_PRIO,
    .stack = s_stack,
    .stack_size = sizeof s_stack
  };
  return pbl_thread_create(&s_thread, &attr);
}
static int prv_enable(const struct pbl_touch *t) {
  s_enabled = true;
  return 0;
}
static int prv_disable(const struct pbl_touch *t) {
  s_enabled = false;
  return 0;
}
static const struct pbl_touch_ops s_ops = {
  .init = prv_init, .enable = prv_enable, .disable = prv_disable
};
#define T5_TOUCH_DEFINE(sym, bus, addr)                                                          \
  PBL_TOUCH_STATE_DEFINE(sym);                                                                   \
  PBL_DEVICE_INSTANCE(sym, struct t5_touch, struct pbl_touch, touch) {                           \
    .touch = PBL_TOUCH_INIT(sym, "t5-gt911", &(bus)->dev, &s_ops, .size_x = 480, .size_y = 800), \
    .io = PBL_I2C_DEV(bus, addr)                                                                 \
  }
#include PBL_DT_INSTANCES(lilygo_t5_gt911)
