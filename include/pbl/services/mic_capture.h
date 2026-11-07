/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <pbl/util/uuid.h>

#include <applib/mic_capture.h>
#include <kernel/pebble_tasks.h>

#define MIC_CAPTURE_FRAME_SAMPLES 320

void mic_capture_service_init(void);
// Positive session token on success; negated MicCaptureStartResult on failure.
int32_t mic_capture_service_start(PebbleTask task);
size_t mic_capture_service_read(PebbleTask task, uint32_t session, int16_t *samples);
bool mic_capture_service_is_active(PebbleTask task, uint32_t session);
void mic_capture_service_stop(PebbleTask task, uint32_t session);
void mic_capture_service_stop_for_task(PebbleTask task);
//! KernelMain: starts capturing for an app that is not running yet, buffering ~1.5 s until its
//! mic_capture_service_start() claims the session. Same return as mic_capture_service_start().
int32_t mic_capture_service_preroll_start(const Uuid *app_uuid);
//! Stops pre-roll `session` if it is still unclaimed, or claimed too if `claimed_too`.
void mic_capture_service_preroll_cancel(uint32_t session, bool claimed_too);
void mic_capture_service_handle_focus_lost(void);
//! The app's microphone grant changed. A null uuid means every app's.
void mic_capture_service_handle_permission_changed(const Uuid *uuid, bool granted);
