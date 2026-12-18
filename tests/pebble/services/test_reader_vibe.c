/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <pbl/drivers/vibe.h>
#include <pbl/services/vibe_pattern.h>

#include <applib/ui/vibes.h>
#include <clar.h>
#include <fake_pbl_malloc.h>
#include <fake_work.h>

bool sys_vibe_pattern_enqueue_step_raw(uint32_t step_duration_ms, int32_t strength);

const struct pbl_vibe *const VIBE = nullptr;
const struct pbl_accel *const ACCEL = nullptr;

uint32_t pbl_accel_get_max_num_samples(const struct pbl_accel *accel) {
  return 32;
}

int pbl_vibe_start(const struct pbl_vibe *vibe, int8_t strength) {
  cl_fail("No motor to start");
  return 0;
}

int pbl_vibe_stop(const struct pbl_vibe *vibe) {
  cl_fail("No motor to stop");
  return 0;
}

void test_reader_vibe__pulses_do_not_allocate_or_schedule_work(void) {
  vibes_init();
  const int before = fake_pbl_malloc_num_net_allocs();
  cl_assert(!sys_vibe_pattern_enqueue_step_raw(500, 100));
  vibes_short_pulse();
  vibes_double_pulse();
  cl_assert_equal_i(before, fake_pbl_malloc_num_net_allocs());
  cl_assert(fake_work_get_next() == nullptr);
  cl_assert(vibes_get_time_since_last_vibe_ms() == UINT32_MAX);
}
