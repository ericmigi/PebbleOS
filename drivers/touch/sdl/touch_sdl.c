/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "touch_sdl_bottom.h"

#include <pbl/drivers/touch.h>
#include <pbl/drivers/touch/sdl.h>
#include <pbl/kernel/work.h>
#include <pbl/util/math.h>

#include <pbl_arch_posix.h>
#ifdef CONFIG_DISPLAY_T5
#include "../../display/t5/lab/lab.h"

#include <errno.h>
#include <stdlib.h>

#include <pbl/kernel/delay.h>
#include <pbl/kernel/irq.h>
#include <pbl/shell/shell.h>
#endif

struct prv_touch_event {
  bool pressed;
  int x;
  int y;
};

static bool s_enabled;
#ifdef CONFIG_DISPLAY_T5
// Preserve press and release even if both arrive in one SDL pump.
static struct prv_touch_event s_events[32];
static unsigned s_head, s_tail;
static void prv_work(struct pbl_work *work) {
  for (;;) {
    pbl_irq_lock();
    if (s_tail == s_head) {
      pbl_irq_unlock();
      break;
    }
    struct prv_touch_event e = s_events[s_tail++ % 32];
    pbl_irq_unlock();
    gt911_frame_t f = {.ts_us = pbl_uptime_ms() * 1000, .count = e.pressed, .pts = {{0, e.x, e.y}}};
    if (!t5_input(f) && s_enabled)
      pbl_touch_report(SDL_TOUCH, e.pressed, e.x * 8 / 9, PBL_MAX(0, e.y - 60) * 8 / 9);
  }
}
static PBL_WORK_DEFINE(s_input, prv_work);
static void prv_touch_isr(void *arg) {
  struct prv_touch_event *e = arg;
  if (s_head - s_tail == 32)
    --s_head;
  s_events[s_head % 32] =
      (struct prv_touch_event){e->pressed, PBL_CLAMP(e->x, 0, 539), PBL_CLAMP(e->y, 0, 959)};
  s_head++;
  pbl_work_submit(&pbl_sys_workq, &s_input);
}
// Exercise the same queue as real mouse events from the native console.
static int prv_test(const struct pbl_shell *sh, size_t argc, char **argv) {
  if (argc != 3 && argc != 4)
    return -EINVAL;
  int x = atoi(argv[1]), y = atoi(argv[2]);
  if (x < 0 || x >= 540 || y < 0 || y >= 960)
    return -EINVAL;
  struct prv_touch_event e = {argc == 3 || atoi(argv[3]), x, y};
  pbl_irq_lock();
  prv_touch_isr(&e);
  if (argc == 3) {
    e.pressed = false;
    prv_touch_isr(&e);
  }
  pbl_irq_unlock();
  return 0;
}
PBL_SHELL_CMD_REGISTER(t5tap, nullptr, "physical x y [down]", prv_test);
#else
static bool s_work_pending;
static struct prv_touch_event s_last;

static void prv_work(void *arg) {
  s_work_pending = false;

  pbl_touch_report(SDL_TOUCH, s_last.pressed, s_last.x, s_last.y);
}

static void prv_touch_isr(void *arg) {
  const struct prv_touch_event *e = arg;

  s_last = (struct prv_touch_event){
    .pressed = e->pressed,
    .x = PBL_CLAMP(e->x, 0, CONFIG_TOUCH_SDL_SIZE_X - 1),
    .y = PBL_CLAMP(e->y, 0, CONFIG_TOUCH_SDL_SIZE_Y - 1),
  };

  if (!s_enabled || s_work_pending) {
    return;
  }

  s_work_pending = pbl_sys_work_call_from_isr(prv_work, nullptr);
}

#endif
void touch_sdl_changed(bool pressed, int x, int y) {
  struct prv_touch_event e = {.pressed = pressed, .x = x, .y = y};

  pbl_posix_irq_run(prv_touch_isr, &e);
}

static int prv_init(const struct pbl_touch *touch) {
#ifdef CONFIG_DISPLAY_T5
  touch_sdl_bottom_init(540, 960);
#else
  touch_sdl_bottom_init(CONFIG_TOUCH_SDL_SIZE_X, CONFIG_TOUCH_SDL_SIZE_Y);
#endif

  return 0;
}

static int prv_enable(const struct pbl_touch *touch) {
  s_enabled = true;

  return 0;
}

static int prv_disable(const struct pbl_touch *touch) {
  s_enabled = false;

  return 0;
}

static const struct pbl_touch_ops s_ops = {
  .init = prv_init,
  .enable = prv_enable,
  .disable = prv_disable,
};

PBL_TOUCH_STATE_DEFINE(pbl_touch_sdl);
const struct pbl_touch pbl_touch_sdl =
    PBL_TOUCH_INIT(pbl_touch_sdl, "touch", nullptr, &s_ops, .size_x = CONFIG_TOUCH_SDL_SIZE_X,
                   .size_y = CONFIG_TOUCH_SDL_SIZE_Y);
PBL_DEVICE_REGISTER(pbl_touch_sdl, &pbl_touch_sdl.dev);
