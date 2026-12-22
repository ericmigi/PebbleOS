/* SPDX-License-Identifier: Apache-2.0 */

#ifdef CONFIG_CROSSPOINT_READER
#include <process_management/app_manager.h>
#include <resource/resource_ids.auto.h>

#ifdef CONFIG_SOC_POSIX
#include <errno.h>
#include <signal.h>
#include <stdlib.h>

#include <pbl/logging/logging.h>

#include <applib/app.h>
#include <applib/app_timer.h>
#include <applib/ui/app_window_stack.h>
#include <applib/ui/window.h>
#ifdef CONFIG_DISPLAY_T5
#include <applib/ui/dialogs/simple_dialog.h>
#endif
#include <spawn.h>
#include <sys/wait.h>

extern char **environ;
static pid_t s_child;

static void prv_wait(void *ctx) {
  const pid_t result = waitpid(s_child, nullptr, WNOHANG);
  if (result == 0 || (result < 0 && errno == EINTR)) {
    app_timer_register(100, prv_wait, nullptr);
    return;
  }
  s_child = 0;
  app_window_stack_pop_all(false);
}

static void prv_main(void) {
  char *program = getenv("PBL_CROSSPOINT");
  char *argv[] = {program, nullptr};
  if (!program || posix_spawn(&s_child, program, nullptr, nullptr, argv, environ)) {
    PBL_LOG_ERR("Set PBL_CROSSPOINT to the CrossPoint simulator executable");
#ifdef CONFIG_DISPLAY_T5
    SimpleDialog *notice = simple_dialog_create("CrossPoint");
    if (notice) {
      Dialog *dialog = simple_dialog_get_dialog(notice);
      dialog_set_text(dialog, "CrossPoint unavailable. Start the paired emulator with run-t5.");
      dialog_set_timeout(dialog, 5000);
      app_simple_dialog_push(notice);
      app_event_loop();
    }
#endif
    return;
  }
  Window *window = window_create();
  app_window_stack_push(window, false);
  app_timer_register(100, prv_wait, nullptr);
  app_event_loop();
  if (s_child > 0) {
    kill(s_child, SIGTERM);
    while (waitpid(s_child, nullptr, 0) < 0 && errno == EINTR) {
    }
  }
  window_destroy(window);
}
#else
#include <pbl/board/partitions.h>
#include <pbl/drivers/flash/partition.h>
#include <pbl/kernel/reboot.h>
#include <pbl/logging/logging.h>

static void prv_main(void) {
  uint8_t header[24];
  if (pbl_flash_partition_read(PART_CROSSPOINT, 0, header, sizeof(header)) || header[0] != 0xe9 ||
      header[12] != 9 || header[13] != 0) {
    PBL_LOG_ERR("Missing CrossPoint S3 image");
    return;
  }
  // One-shot launch request in RTC slow memory, consumed by the boot trampoline.
  *(volatile uint32_t *)0x50001ff0 = 0x43505244;
  pbl_reboot();
}
#endif

const PebbleProcessMd *crosspoint_get_app_info(void) {
  static const PebbleProcessMdSystem info = {
    .common =
        {
          .main_func = prv_main,
          .uuid =
              {0xd9, 0x64, 0xd2, 0xca, 0xbc, 0x62, 0x41, 0x7a, 0xa1, 0x36, 0x3f, 0x97, 0xcd, 0xe2,
               0xfa, 0xb0},
        },
    .name = "CrossPoint",
    .icon_resource_id = RESOURCE_ID_CROSSPOINT_BOOK,
  };
  return &info.common;
}
#endif
