// SPDX-License-Identifier: Apache-2.0
#ifdef CONFIG_DISPLAY_T5
#include <pbl/drivers/display/t5.h>

#include <applib/app.h>
#include <applib/app_timer.h>
#include <applib/ui/app_window_stack.h>
#include <applib/ui/window.h>
#include <process_management/app_manager.h>
#include <resource/resource_ids.auto.h>

// The ED047TC1 driver owns the full-resolution canvas while this app runs.
static void prv_check(void *unused) {
  if (!t5_demo_active() || !app_timer_register(100, prv_check, nullptr)) {
    app_window_stack_pop_all(false);
  }
}

static void prv_main(void) {
  Window *window = window_create();
  if (!window)
    return;
  app_window_stack_push(window, false);
  t5_demo_show(true);
  prv_check(nullptr);
  app_event_loop();
  t5_demo_show(false);
  window_destroy(window);
}

const PebbleProcessMd *ink_demo_get_app_info(void) {
  static const PebbleProcessMdSystem info = {
    .common =
        {
          .main_func = prv_main,
          .uuid =
              {0x55, 0x68, 0x72, 0xac, 0x6f, 0xec, 0x4d, 0x90, 0x96, 0x40, 0xbf, 0xc4, 0x7c, 0x97,
               0x73, 0xc0},
        },
    .name = "Ink Demo",
    .icon_resource_id = RESOURCE_ID_MOVIE_EVENT_TINY,
  };
  return &info.common;
}
#endif
