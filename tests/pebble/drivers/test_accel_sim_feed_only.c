/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <pbl/drivers/accel.h>
#include <pbl/drivers/imu/sim.h>

#include <clar.h>
#include <fake_mutex.h>
#include <fake_rtc.h>
#include <fake_work.h>

static int s_delivered;

static void prv_samples(const struct pbl_accel *accel, const AccelRawBatch *batch, void *data) {
  s_delivered += batch->num_samples;
}

static const struct pbl_accel_listener s_listener = {.samples = prv_samples};

void test_accel_sim_feed_only__initialize(void) {
  cl_assert_equal_i(pbl_device_init(&SIM_ACCEL->dev), 0);
  cl_assert_equal_i(pbl_accel_set_listener(SIM_ACCEL, &s_listener), 0);
  cl_assert_equal_i(pbl_accel_set_sampling_interval(SIM_ACCEL, 40000, nullptr), 0);
  cl_assert_equal_i(pbl_accel_set_num_samples(SIM_ACCEL, 25), 0);
  cl_assert_equal_p(fake_work_get_next(), nullptr);
  s_delivered = 0;
}

void test_accel_sim_feed_only__cleanup(void) {
  pbl_accel_sim_flush(SIM_ACCEL);
  pbl_accel_set_num_samples(SIM_ACCEL, 0);
  pbl_accel_set_listener(SIM_ACCEL, nullptr);
  fake_mutex_reset(true);
  fake_work_cleanup();
}

void test_accel_sim_feed_only__stops_at_end_and_latches_last_sample(void) {
  const struct pbl_accel_sim_sample samples[] = {{.x = 1}, {.x = 2}};
  cl_assert_equal_i(pbl_accel_sim_feed(SIM_ACCEL, samples, 2), 2);
  fake_work_fire(fake_work_get_next());
  fake_work_fire(fake_work_get_next());
  cl_assert_equal_i(s_delivered, 2);
  cl_assert_equal_p(fake_work_get_next(), nullptr);
  struct pbl_accel_sample last;
  cl_assert_equal_i(pbl_accel_peek(SIM_ACCEL, &last), 0);
  cl_assert_equal_i(last.x, 2);
}

void test_accel_sim_feed_only__flush_cancels_next_tick(void) {
  const struct pbl_accel_sim_sample sample = {.x = 1};
  cl_assert_equal_i(pbl_accel_sim_feed(SIM_ACCEL, &sample, 1), 1);
  cl_assert(fake_work_get_next() != nullptr);
  pbl_accel_sim_flush(SIM_ACCEL);
  cl_assert_equal_p(fake_work_get_next(), nullptr);
  cl_assert_equal_i(s_delivered, 0);
}
