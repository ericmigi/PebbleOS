/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <stdint.h>
#include <string.h>

#include <pbl/kernel/syscall.h>
#include <pbl/logging/logging.h>
#include <pbl/services/index_ring.h>
#include <pbl/util/uuid.h>

#include <kernel/event_loop.h>
#include <kernel/events.h>
#include <process_management/app_install_manager.h>
#include <process_management/app_manager.h>
#include <shell/prefs.h>

PBL_LOG_MODULE_DEFINE(service_index_ring, CONFIG_SERVICE_INDEX_RING_LOG_LEVEL);

// ponytail: the Index watchapp is the only consumer; make the target app a setting if others
// want ring presses while closed.
static const Uuid s_index_app_uuid = UuidMake(0xf7, 0x7f, 0xce, 0x2d, 0x60, 0x16, 0x47, 0xd5, 0x84,
                                              0xdb, 0x98, 0x43, 0x35, 0x03, 0x96, 0x81);

// Only written on KernelMain.
static bool s_pressed;

static void prv_launch_index_app(void) {
  const AppInstallId id = app_install_get_id_for_uuid(&s_index_app_uuid);
  if (id == INSTALL_ID_INVALID) {
    PBL_LOG_WRN("Index watchapp not installed");
    return;
  }
  // A no-op if it is already running; it then gets the event instead.
  app_manager_put_launch_app_event(&(AppLaunchEventConfig){
    .id = id,
    .common.reason = APP_LAUNCH_SYSTEM,
  });
}

static void prv_handle_report(void *data) {
  const bool pressed = (uintptr_t)data != 0;
  // Drops a press queued just before Index Scan was turned off.
  if (pressed == s_pressed || (pressed && !index_ring_get_scan_enabled())) {
    return;
  }
  s_pressed = pressed;
  PBL_LOG_DBG("Ring button %s", pressed ? "down" : "up");

  PebbleEvent e = {
    .type = PEBBLE_INDEX_RING_EVENT,
    .index_ring = {.pressed = pressed},
  };
  event_put(&e);

  if (pressed) {
    prv_launch_index_app();
  }
}

void index_ring_report(bool pressed) {
  launcher_task_add_callback(prv_handle_report, (void *)(uintptr_t)pressed);
}

bool index_ring_is_pressed(void) {
  return s_pressed;
}

PBL_SYSCALL(bool, sys_index_ring_is_pressed) {
  return index_ring_is_pressed();
}

bool index_ring_get_scan_enabled(void) {
  return shell_prefs_get_index_scan_enabled();
}

void index_ring_set_scan_enabled(bool enabled) {
  shell_prefs_set_index_scan_enabled(enabled);
}

static void prv_apply_scan_enabled(void *unused) {
  const bool enabled = index_ring_get_scan_enabled();
#ifdef CONFIG_BT
  pbl_bt_index01_scan_set(enabled);
#endif
  if (!enabled) {
    prv_handle_report((void *)false);
  }
}

void index_ring_handle_prefs_changed(void) {
  launcher_task_add_callback(prv_apply_scan_enabled, nullptr);
}

#if defined(CONFIG_SHELL) && !defined(CONFIG_RECOVERY_FW)
#include <errno.h>

#include <pbl/shell/shell.h>

static int prv_cmd_press(const struct pbl_shell *sh, size_t argc, char **argv) {
  index_ring_report(true);
  return 0;
}

static int prv_cmd_release(const struct pbl_shell *sh, size_t argc, char **argv) {
  index_ring_report(false);
  return 0;
}

static int prv_cmd_scan(const struct pbl_shell *sh, size_t argc, char **argv) {
  if (strcmp(argv[1], "on") == 0) {
    index_ring_set_scan_enabled(true);
  } else if (strcmp(argv[1], "off") == 0) {
    index_ring_set_scan_enabled(false);
  } else {
    pbl_shell_error(sh, "invalid mode '%s'", argv[1]);
    return -EINVAL;
  }
  return 0;
}

static const struct pbl_shell_cmd sub_index_ring[] = {
  PBL_SHELL_CMD_ARG(press, nullptr, "Report the ring button down", prv_cmd_press, 1, 0),
  PBL_SHELL_CMD_ARG(release, nullptr, "Report the ring button up", prv_cmd_release, 1, 0),
  PBL_SHELL_CMD_ARG(scan, nullptr, "Set the Index Scan setting <on|off>", prv_cmd_scan, 2, 0),
  PBL_SHELL_SUBCMD_SET_END,
};

PBL_SHELL_CMD_REGISTER(index_ring, sub_index_ring, "Index 01 ring input", nullptr);
#endif
