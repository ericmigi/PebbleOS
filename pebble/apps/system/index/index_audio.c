/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#ifdef CONFIG_APP_INDEX

#include "index_private.h"

#include <pbl/util/math.h>

#include <applib/mic_capture.h>

static uint8_t *prv_spool_take(void) {
  return app_malloc(INDEX_SPOOL_SIZE);
}

static void prv_spool_give(uint8_t *spool) {
  app_free(spool);
}

static void prv_data(const int16_t *samples, size_t count, void *context) {
  IndexApp *app = context;
  if (!app->recording || !app->spool) {
    return;
  }
  uint64_t energy = 0;
  for (size_t i = 0; i < count; i++) {
    energy += samples[i] * samples[i];
  }
  const uint32_t mean = count ? energy / count : 0;
  app->loudest = PBL_MAX(app->loudest, mean);
  if (app->spool_len + (int32_t)(count / 4) > INDEX_SPOOL_SIZE) {
    // Full: the poll sees the mic stopped and sends what there is.
    mic_capture_stop();
    return;
  }
  app->spool_len += index_adpcm_encode(&app->adpcm, samples, count, app->spool + app->spool_len);
}

static void prv_stopped(MicCaptureStopReason reason, void *context) {
  // The poll ends the recording.
}

int index_audio_start(IndexApp *app) {
  if (!app->spool) {
    app->spool = prv_spool_take();
    if (!app->spool) {
      return MicCaptureStartErrNoMemory;
    }
  }
  app->spool_len = 0;
  app->adpcm = (IndexAdpcm){};
  app->loudest = 0;
  app->peak_db10 = INDEX_LEVEL_PEAK_START;
  app->endpoint = (IndexEndpoint){};
  return mic_capture_start((MicCaptureHandlers){.data = prv_data, .stopped = prv_stopped}, app);
}

void index_audio_stop(IndexApp *app) {
  mic_capture_stop();
}

void index_audio_free(IndexApp *app) {
  mic_capture_stop();
  if (app->spool) {
    prv_spool_give(app->spool);
    app->spool = nullptr;
  }
  app->spool_len = 0;
}

uint32_t index_audio_take_rms(IndexApp *app) {
  const uint32_t rms = integer_sqrt(app->loudest);
  app->loudest = 0;
  return rms;
}

#endif
