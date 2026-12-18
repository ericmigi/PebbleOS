/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#ifdef CONFIG_SHELL

#include <pbl/kernel/time.h>
#include <pbl/shell/shell.h>

#ifdef CONFIG_TOUCH
#include <pbl/services/notifications/notifications.h>
#include <pbl/services/timeline/item.h>

static int prv_cmd_test(const struct pbl_shell *sh, size_t argc, char **argv) {
  AttributeList attr_list = {};
  attribute_list_add_cstring(&attr_list, AttributeIdTitle, "Touch Test");
  attribute_list_add_cstring(
      &attr_list, AttributeIdBody,
      "Swipe up to read the rest of this notification. Swipe right to go back.\n\n"
      "First stop\nMeet at the library entrance at 9:30. Bring a notebook and a pencil.\n\n"
      "Second stop\nFollow the river path east to the footbridge. The path turns left just "
      "before the old mill.\n\n"
      "Lunch\nThere are tables under the trees behind the museum. Bring water and a packed "
      "lunch. If it rains, meet inside the station instead.\n\n"
      "Return trip\nThe last train leaves at 5:15. Allow twenty minutes to walk back from the "
      "museum.\n\nEnd of notification.");

  AttributeList dismiss_attr = {};
  attribute_list_add_cstring(&dismiss_attr, AttributeIdTitle, "Dismiss");
  TimelineItemActionGroup action_group = {
    .num_actions = 1,
    .actions = (TimelineItemAction[]){
      {.id = 0, .type = TimelineItemActionTypeDismiss, .attr_list = dismiss_attr},
    },
  };

  TimelineItem *item =
      timeline_item_create_with_attributes(pbl_realtime(), 0, TimelineItemTypeNotification,
                                           LayoutIdNotification, &attr_list, &action_group);
  attribute_list_destroy_list(&attr_list);
  attribute_list_destroy_list(&dismiss_attr);
  notifications_add_notification(item);
  timeline_item_destroy(item);

  pbl_shell_print(sh, "test notification added");
  return 0;
}
#endif

PBL_SHELL_SUBCMD_SET_CREATE(sub_notif);
PBL_SHELL_CMD_REGISTER(notif, sub_notif, "Notifications", nullptr);

#ifdef CONFIG_TOUCH
PBL_SHELL_SUBCMD_ADD(sub_notif, test, nullptr, "Add a long scrollable test notification",
                     prv_cmd_test, 0, 0);
#endif

#endif
