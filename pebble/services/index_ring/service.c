/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <stdint.h>
#include <string.h>

#include <pbl/kernel/syscall.h>
#include <pbl/logging/logging.h>
#include <pbl/services/index_ring.h>
#include <pbl/services/mic_capture.h>
#include <pbl/services/new_timer/new_timer.h>
#include <pbl/util/uuid.h>

#include <applib/index_ring_service.h>
#include <kernel/event_loop.h>
#include <kernel/events.h>
#include <process_management/app_install_manager.h>
#include <process_management/app_manager.h>
#include <shell/normal/watchface.h>
#include <shell/prefs.h>

PBL_LOG_MODULE_DEFINE(service_index_ring, CONFIG_SERVICE_INDEX_RING_LOG_LEVEL);

// ponytail: the Index watchapp is the only consumer; make the target app a setting if others
// want ring presses while closed.
static const Uuid s_index_app_uuid = UuidMake(0xf7, 0x7f, 0xce, 0x2d, 0x60, 0x16, 0x47, 0xd5, 0x84,
                                              0xdb, 0x98, 0x43, 0x35, 0x03, 0x96, 0x81);

// A press held past HOLD_MS is a hold, to record; a shorter one is a click, the phone's (it gets
// clicks from the ring itself). The mic starts at the press either way, so a hold keeps every
// word from the press on.
// ponytail: edges come up to ~0.5 s late, so HOLD_MS is loose; tune it on the watch.
#define HOLD_MS 400
// A pre-roll the app hasn't claimed by then is dropped: the mic's buffer holds ~1.5 s.
#define CLAIM_MS 1500

// Only written on KernelMain.
static IndexRingState s_state;
static bool s_launched;          // this press opened Index: a click goes back to the watchface
static uint32_t s_preroll;       // the press's mic session, 0 if none
static TimerID s_timer = TIMER_INVALID_ID;
static uint32_t s_timer_gen;     // a timer callback from before the last restart is stale

static bool prv_index_app_is_current(void) {
  const PebbleProcessMd *md = app_manager_get_current_app_md();
  return md != nullptr && uuid_equal(&md->uuid, &s_index_app_uuid);
}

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

static void prv_set_state(IndexRingState state) {
  s_state = state;
  PebbleEvent e = {
    .type = PEBBLE_INDEX_RING_EVENT,
    .index_ring = {.state = state},
  };
  event_put(&e);
}

static void prv_timer_fired(void *data);

static void prv_start_timer(uint32_t ms) {
  if (s_timer == TIMER_INVALID_ID) {
    s_timer = new_timer_create();
  }
  s_timer_gen++;
  new_timer_start(s_timer, ms, prv_timer_fired, (void *)(uintptr_t)s_timer_gen, 0);
}

static void prv_cancel_preroll(bool claimed_too) {
  if (s_preroll != 0) {
    mic_capture_service_preroll_cancel(s_preroll, claimed_too);
    s_preroll = 0;
  }
}

static void prv_timer_kernel(void *data) {
  if ((uint32_t)(uintptr_t)data != s_timer_gen) {
    return;
  }
  if (s_state == IndexRingStateDown) {
    PBL_LOG_INFO("Ring hold");
    prv_set_state(IndexRingStateHeld);
    prv_start_timer(CLAIM_MS - HOLD_MS);
  } else {
    // Index never took the mic (not installed, or it failed): don't leave it on.
    prv_cancel_preroll(false);
  }
}

static void prv_timer_fired(void *data) {
  launcher_task_add_callback(prv_timer_kernel, data);
}

static void prv_handle_report(void *data) {
  const bool pressed = (uintptr_t)data != 0;
  // Drops a press queued just before Index Scan was turned off.
  if (pressed == (s_state != IndexRingStateUp) || (pressed && !index_ring_get_scan_enabled())) {
    return;
  }
  PBL_LOG_INFO("Ring button %s", pressed ? "down" : "up");

  if (pressed) {
    // Busy if Index is already recording (e.g. from Select): the press then changes nothing.
    const int32_t session = mic_capture_service_preroll_start(&s_index_app_uuid);
    s_preroll = session > 0 ? (uint32_t)session : 0;
    if (session <= 0) {
      PBL_LOG_INFO("Ring pre-roll not started: %d", (int)-session);
    }
    s_launched = !prv_index_app_is_current();
    prv_set_state(IndexRingStateDown);
    prv_launch_index_app();
    prv_start_timer(HOLD_MS);
    return;
  }

  if (s_state == IndexRingStateHeld) {
    // A hold ended; the claim timer runs on, for an Index still on its way.
    prv_set_state(IndexRingStateUp);
    return;
  }
  // A click: none of it was for Index.
  s_timer_gen++;
  if (s_timer != TIMER_INVALID_ID) {
    new_timer_stop(s_timer);
  }
  prv_cancel_preroll(true);
  prv_set_state(IndexRingStateUp);
  if (s_launched) {
    s_launched = false;
    watchface_launch_default(nullptr);
  }
}

void index_ring_report(bool pressed) {
  launcher_task_add_callback(prv_handle_report, (void *)(uintptr_t)pressed);
}

uint8_t index_ring_get_state(void) {
  return s_state;
}

PBL_SYSCALL(uint8_t, sys_index_ring_get_state) {
  return index_ring_get_state();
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
