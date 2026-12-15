/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <errno.h>
#include <stdlib.h>

#include <pbl/drivers/touch.h>
#include <pbl/kernel/time.h>
#include <pbl/kernel/work.h>
#include <pbl/shell/shell.h>

static bool s_shell_enabled;

static int prv_cmd_info(const struct pbl_shell *sh, size_t argc, char **argv) {
  const struct pbl_touch_props *props = pbl_touch_get_props(TOUCH);

  pbl_shell_print(sh, "device: %s (%s)", pbl_device_name(&TOUCH->dev),
                  pbl_device_is_ready(&TOUCH->dev) ? "ready" : "not ready");
  pbl_shell_print(sh, "size: %ux%u", props->size_x, props->size_y);
  pbl_shell_print(sh, "inverted: x=%d y=%d, swapped: %d", props->inverted_x, props->inverted_y,
                  props->swapped_x_y);
  pbl_shell_print(sh, "users: %u", TOUCH->state->users);

  return 0;
}

static int prv_cmd_read(const struct pbl_shell *sh, size_t argc, char **argv) {
  struct pbl_touch_sample sample;

  if (!pbl_device_is_ready(&TOUCH->dev)) {
    pbl_shell_error(sh, "not ready");
    return -ENODEV;
  }

  pbl_touch_get_last(TOUCH, &sample);
  pbl_shell_print(sh, "%s x=%d y=%d", sample.down ? "down" : "up", sample.x, sample.y);

  return 0;
}

static int prv_cmd_enable(const struct pbl_shell *sh, size_t argc, char **argv) {
  int ret;

  if (s_shell_enabled) {
    return 0;
  }

  ret = pbl_touch_enable(TOUCH);
  if (ret != 0) {
    pbl_shell_error(sh, "enable failed (%d)", ret);
    return ret;
  }

  s_shell_enabled = true;

  return 0;
}

static int prv_cmd_disable(const struct pbl_shell *sh, size_t argc, char **argv) {
  int ret;

  if (!s_shell_enabled) {
    return 0;
  }

  s_shell_enabled = false;

  ret = pbl_touch_disable(TOUCH);
  if (ret != 0) {
    pbl_shell_error(sh, "disable failed (%d)", ret);
  }

  return ret;
}

static int prv_parse_xy(const struct pbl_shell *sh, const char *xs, const char *ys, uint16_t *out_x,
                        uint16_t *out_y) {
  const struct pbl_touch_props *props = pbl_touch_get_props(TOUCH);
  char *endx = nullptr;
  char *endy = nullptr;
  long x = strtol(xs, &endx, 10);
  long y = strtol(ys, &endy, 10);
  if (endx == xs || *endx != '\0' || endy == ys || *endy != '\0' || x < 0 || y < 0 ||
      x >= props->size_x || y >= props->size_y) {
    pbl_shell_error(sh, "invalid coords (range 0..%u, 0..%u)", props->size_x - 1U,
                    props->size_y - 1U);
    return -EINVAL;
  }
  *out_x = (uint16_t)x;
  *out_y = (uint16_t)y;
  return 0;
}

static int prv_cmd_down(const struct pbl_shell *sh, size_t argc, char **argv) {
  uint16_t x, y;
  if (!pbl_device_is_ready(&TOUCH->dev)) {
    pbl_shell_error(sh, "not ready");
    return -ENODEV;
  }
  int ret = prv_parse_xy(sh, argv[1], argv[2], &x, &y);
  if (ret != 0) {
    return ret;
  }
  pbl_touch_report(TOUCH, true, x, y);
  return 0;
}

static int prv_cmd_up(const struct pbl_shell *sh, size_t argc, char **argv) {
  uint16_t x, y;
  if (!pbl_device_is_ready(&TOUCH->dev)) {
    pbl_shell_error(sh, "not ready");
    return -ENODEV;
  }
  if (argc == 2) {
    pbl_shell_error(sh, "usage: touch up [x y]");
    return -EINVAL;
  }
  if (argc >= 3) {
    int ret = prv_parse_xy(sh, argv[1], argv[2], &x, &y);
    if (ret != 0) {
      return ret;
    }
  } else {
    struct pbl_touch_sample sample;
    pbl_touch_get_last(TOUCH, &sample);
    // Undo the reporting transform before injecting the last position.
    const struct pbl_touch_props *props = pbl_touch_get_props(TOUCH);
    x = props->swapped_x_y ? sample.y : sample.x;
    y = props->swapped_x_y ? sample.x : sample.y;
    if (props->inverted_x) {
      x = props->size_x - 1U - x;
    }
    if (props->inverted_y) {
      y = props->size_y - 1U - y;
    }
  }
  pbl_touch_report(TOUCH, false, x, y);
  return 0;
}

static const struct pbl_shell *s_tap_shell;
static uint16_t s_tap_x, s_tap_y;

static void prv_tap_done(struct pbl_work *work) {
  pbl_touch_report(TOUCH, false, s_tap_x, s_tap_y);
  pbl_shell_cmd_done(s_tap_shell, 0);
}

static PBL_DELAYED_WORK_DEFINE(s_tap_work, prv_tap_done);

static int prv_cmd_tap(const struct pbl_shell *sh, size_t argc, char **argv) {
  uint16_t x, y;
  if (!pbl_device_is_ready(&TOUCH->dev)) {
    pbl_shell_error(sh, "not ready");
    return -ENODEV;
  }
  int ret = prv_parse_xy(sh, argv[1], argv[2], &x, &y);
  if (ret != 0) {
    return ret;
  }
  uint32_t hold_ms = 25U;
  if (argc >= 4) {
    char *end = nullptr;
    long v = strtol(argv[3], &end, 10);
    if (end == argv[3] || *end != '\0' || v < 1 || v > 5000) {
      pbl_shell_error(sh, "invalid hold ms (1..5000)");
      return -EINVAL;
    }
    hold_ms = (uint32_t)v;
  }
  if (pbl_delayed_work_is_pending(&s_tap_work)) {
    return -EBUSY;
  }
  s_tap_shell = sh;
  s_tap_x = x;
  s_tap_y = y;
  pbl_touch_report(TOUCH, true, x, y);
  pbl_delayed_work_schedule(&pbl_sys_workq, &s_tap_work, PBL_MSEC(hold_ms));
  return -EINPROGRESS;
}

PBL_SHELL_SUBCMD_SET_CREATE(sub_touch);
PBL_SHELL_CMD_REGISTER(touch, sub_touch, "Touchscreen", nullptr);

PBL_SHELL_SUBCMD_ADD(sub_touch, info, nullptr, "Show the touchscreen properties and users",
                     prv_cmd_info, 0, 0);
PBL_SHELL_SUBCMD_ADD(sub_touch, read, nullptr, "Show the last sample", prv_cmd_read, 0, 0);
PBL_SHELL_SUBCMD_ADD(sub_touch, enable, nullptr, "Hold the touchscreen powered up", prv_cmd_enable,
                     0, 0);
PBL_SHELL_SUBCMD_ADD(sub_touch, disable, nullptr, "Release the hold taken by enable",
                     prv_cmd_disable, 0, 0);
PBL_SHELL_SUBCMD_ADD(sub_touch, down, nullptr, "Inject touch down: touch down <x> <y>",
                     prv_cmd_down, 3, 0);
PBL_SHELL_SUBCMD_ADD(sub_touch, up, nullptr, "Inject touch up: touch up [x y]", prv_cmd_up, 1, 2);
PBL_SHELL_SUBCMD_ADD(sub_touch, tap, nullptr, "Inject touch tap: touch tap <x> <y> [ms]",
                     prv_cmd_tap, 3, 1);
