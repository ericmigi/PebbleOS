/* SPDX-License-Identifier: Apache-2.0 */
#include "ssd2677_frame.h"

#include <string.h>

#include <clar.h>

static struct ssd2677_frame old, next;

void test_ssd2677__pack(void) {
  for (unsigned hi = 0; hi < 16; ++hi) {
    for (unsigned lo = 0; lo < 16; ++lo) {
      uint8_t packed = ssd2677_pair(hi, lo);
      for (unsigned i = 0; i < 4; ++i)
        cl_assert_equal_i((((hi >> i) & 1) << 1) | ((lo >> i) & 1), (packed >> (2 * i)) & 3);
    }
  }
}

void test_ssd2677__corners(void) {
  uint8_t cells[120] = {1};
  cells[119] = 2 << 6;
  memset(&next, 0, sizeof(next));
  ssd2677_map_row(&next, 0, false, cells);
  cl_assert_equal_i(1, next.light[99]);
  cl_assert_equal_i(1, next.dark[SSD2677_PLANE - 1]);
  ssd2677_map_row(&next, 0, true, cells);
  cl_assert_equal_i(128, next.dark[0]);
  cl_assert_equal_i(128, next.light[47900]);
  ssd2677_map_row(&next, 799, true, cells);
  cl_assert_equal_i(1, next.light[SSD2677_PLANE - 1]);
  cl_assert_equal_i(1, next.dark[99]);
}

// 0 white, 1 light grey, 2 dark grey, 3 black.
static void prv_target(unsigned shade) {
  memset(&next, 0, sizeof(next));
  next.base[0] = shade < 2;
  next.light[0] = shade == 1;
  next.dark[0] = shade == 2;
}

void test_ssd2677__all_transitions(void) {
  for (unsigned from = 0; from < 4; ++from) {
    for (unsigned to = 0; to < 4; ++to) {
      memset(&old, 0, sizeof(old));
      prv_target(from);
      ssd2677_prepare(&old, &next, false);
      old = next;
      prv_target(to);
      struct ssd2677_plan plan = ssd2677_prepare(&old, &next, true);
      cl_assert(!plan.overlay);
      cl_assert_equal_i(from != to && !(from == 3 && (to == 1 || to == 2)), plan.changed);
      if (plan.changed)
        cl_assert_equal_i(to == 0, next.base[0]);
      old = next;
      prv_target(to);
      plan = ssd2677_prepare(&old, &next, false);
      cl_assert_equal_i(0, plan.changed);
      cl_assert_equal_i(from != to && (to == 1 || to == 2), plan.overlay);
      old = next;
      prv_target(to);
      plan = ssd2677_prepare(&old, &next, false);
      cl_assert(!plan.changed && !plan.overlay);
    }
  }
}

void test_ssd2677__changed_neighbour(void) {
  memset(&old, 0, sizeof(old));
  prv_target(1);
  ssd2677_prepare(&old, &next, false);
  old = next;
  prv_target(1);
  next.base[0] |= 2;
  struct ssd2677_plan plan = ssd2677_prepare(&old, &next, true);
  cl_assert_equal_i(1, plan.changed);
  cl_assert_equal_i(1, old.base[0]);
  cl_assert_equal_i(3, next.base[0]);
  cl_assert_equal_i(1, next.light[0]);
}
