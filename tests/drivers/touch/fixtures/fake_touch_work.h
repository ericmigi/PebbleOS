/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <fake_work.h>

// Complete boosted reads immediately. The test advances delayed retries explicitly.
void pbl_work_init(struct pbl_work *work, pbl_work_fn_t fn) {
  *work = (struct pbl_work)PBL_WORK_INITIALIZER(fn);
}

bool pbl_work_submit_boosted(struct pbl_workq *q, struct pbl_work *work) {
  work->fn(work);
  return true;
}
