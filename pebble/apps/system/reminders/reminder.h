/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <time.h>

#include <process_management/pebble_process_md.h>

const PebbleProcessMd *reminder_app_get_info(void);

bool reminder_create(const char *title, time_t timestamp);
#ifdef CONFIG_READER_TYPED_REPLY
void reader_reminder_main(void);
#endif
