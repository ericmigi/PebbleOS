/* SPDX-License-Identifier: Apache-2.0 */

#if defined(CONFIG_AUDIO_TDECK_A7682E) && defined(CONFIG_SERVICE_MIC_CAPTURE)

#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include <pbl/drivers/audio/a7682e.h>
#include <pbl/i18n/i18n.h>
#include <pbl/kernel/malloc.h>
#include <pbl/util/byteorder.h>
#include <pbl/util/math.h>

#include <applib/app.h>
#include <applib/app_malloc.h>
#include <applib/mic_capture.h>
#include <applib/ui/ui.h>
#include <process_management/pebble_process_md.h>
#include <resource/resource_ids.auto.h>

enum {
  RATE = MIC_CAPTURE_SAMPLE_RATE / 2,
  MAX_SECONDS = 4,
  WAV_HEADER_SIZE = 44,
  SAMPLE_BYTES = sizeof(int16_t),
};

typedef struct {
  atomic_uint references;
  atomic_int playback_result;
  size_t capacity;
  size_t samples;
  uint32_t id;
  bool leveled;
  uint8_t wav[];
} RecorderClip;

typedef struct {
  Window window;
  MenuLayer menu;
  TextLayer title;
  TextLayer status;
  RecorderClip *clip;
  AppTimer *timer;
  bool recording;
  bool preparing;
  bool playing;
  bool play_requested;
  char status_text[48];
} RecorderApp;

static uint32_t s_next_clip_id;
static void prv_submit(RecorderApp *app, bool play);

static void prv_release(RecorderClip *clip) {
  if (clip && atomic_fetch_sub(&clip->references, 1) == 1) {
    pbl_free(clip);
  }
}

static void prv_status(RecorderApp *app, const char *message) {
  text_layer_set_text(&app->status, message);
  menu_layer_reload_data(&app->menu);
}

static void prv_clip_ready(RecorderApp *app) {
  const unsigned tenths = (unsigned)(app->clip->samples * 10 / RATE);
  snprintf(app->status_text, sizeof(app->status_text), "Clip ready  %u.%u s", tenths / 10,
           tenths % 10);
  prv_status(app, app->clip->samples ? app->status_text : "No audio captured");
}

static void prv_stop(RecorderApp *app) {
  mic_capture_stop();
  app->recording = false;
  if (app->clip->samples) {
    prv_submit(app, false);
  } else {
    prv_clip_ready(app);
  }
}

static void prv_data(const int16_t *samples, size_t count, void *context) {
  RecorderApp *app = context;
  RecorderClip *clip = app->clip;
  const size_t pairs = PBL_MIN(count / 2, clip->capacity - clip->samples);
  uint8_t *out = clip->wav + WAV_HEADER_SIZE + clip->samples * SAMPLE_BYTES;
  // Average pairs before decimating to the modem's 8 kHz playback format.
  for (size_t i = 0; i < pairs; i++) {
    const int32_t average = ((int32_t)samples[2 * i] + samples[2 * i + 1]) / 2;
    pbl_put_le16((uint16_t)average, out + i * SAMPLE_BYTES);
  }
  clip->samples += pairs;
  if (clip->samples == clip->capacity) {
    prv_stop(app);
  }
}

static void prv_interrupted(MicCaptureStopReason reason, void *context) {
  RecorderApp *app = context;
  app->recording = false;
  prv_status(app, app->clip->samples ? "Interrupted. Clip available." : "Recording interrupted");
}

static RecorderClip *prv_allocate_clip(void) {
  for (unsigned seconds = MAX_SECONDS; seconds > 0; --seconds) {
    const size_t samples = seconds * RATE;
    RecorderClip *clip = pbl_malloc(sizeof(*clip) + WAV_HEADER_SIZE + samples * SAMPLE_BYTES);
    if (clip) {
      atomic_init(&clip->references, 1);
      atomic_init(&clip->playback_result, 0);
      clip->capacity = samples;
      clip->samples = 0;
      return clip;
    }
  }
  return NULL;
}

static void prv_record(RecorderApp *app) {
  if (app->recording) {
    prv_stop(app);
    return;
  }
  if (app->playing || app->preparing) {
    return;
  }
  if (!app->clip) {
    app->clip = prv_allocate_clip();
    if (!app->clip) {
      prv_status(app, "Not enough memory");
      return;
    }
  }
  const MicCaptureHandlers handlers = {.data = prv_data, .stopped = prv_interrupted};
  const MicCaptureStartResult result = mic_capture_start(handlers, app);
  if (result != MicCaptureStartOk) {
    prv_status(app, result == MicCaptureStartErrBusy ? "Microphone busy" : "Could not record");
    return;
  }
  app->clip->samples = 0;
  app->clip->leveled = false;
  if (++s_next_clip_id == 0) {
    ++s_next_clip_id;
  }
  app->clip->id = s_next_clip_id;
  (void)pbl_audio_a7682e_warmup();
  app->recording = true;
  snprintf(app->status_text, sizeof(app->status_text), "Recording up to %u s",
           (unsigned)(app->clip->capacity / RATE));
  prv_status(app, app->status_text);
}

static void prv_write_wav_header(RecorderClip *clip) {
  uint8_t *wav = clip->wav;
  const uint32_t bytes = clip->samples * SAMPLE_BYTES;
  memcpy(wav, "RIFF", 4);
  pbl_put_le32(WAV_HEADER_SIZE + bytes - 8, wav + 4);
  memcpy(wav + 8, "WAVEfmt ", 8);
  pbl_put_le32(16, wav + 16);
  pbl_put_le16(1, wav + 20); // PCM
  pbl_put_le16(1, wav + 22); // Mono
  pbl_put_le32(RATE, wav + 24);
  pbl_put_le32(RATE * SAMPLE_BYTES, wav + 28);
  pbl_put_le16(SAMPLE_BYTES, wav + 32);
  pbl_put_le16(SAMPLE_BYTES * 8, wav + 34);
  memcpy(wav + 36, "data", 4);
  pbl_put_le32(bytes, wav + 40);
}

static void prv_level_clip(RecorderClip *clip) {
  if (clip->leveled) {
    return;
  }
  clip->leveled = true;
  uint8_t *samples = clip->wav + WAV_HEADER_SIZE;
  int32_t total = 0;
  for (size_t i = 0; i < clip->samples; i++) {
    total += (int16_t)pbl_get_le16(samples + i * SAMPLE_BYTES);
  }
  const int32_t mean = total / (int32_t)clip->samples;
  int32_t peak = 0;
  uint32_t absolute_total = 0;
  for (size_t i = 0; i < clip->samples; i++) {
    const int32_t sample = (int16_t)pbl_get_le16(samples + i * SAMPLE_BYTES) - mean;
    const int32_t magnitude = sample < 0 ? -sample : sample;
    peak = PBL_MAX(peak, magnitude);
    absolute_total += (uint32_t)magnitude;
  }
  if (!peak) {
    return;
  }
  // Set playback gain from both the average level and the peak. Limit transients separately
  // so a single tap on the keyboard doesn't make the rest of the speech quiet.
  const int32_t unity = 256;
  const int32_t average = PBL_MAX(1U, absolute_total / clip->samples);
  const int32_t gain =
      PBL_CLAMP(PBL_MAX(31500 * unity / peak, 12000 * unity / average), unity, 16 * unity);
  const int32_t knee = 20000;
  const int32_t headroom = INT16_MAX - knee;
  for (size_t i = 0; i < clip->samples; i++) {
    uint8_t *p = samples + i * SAMPLE_BYTES;
    const int32_t sample = ((int16_t)pbl_get_le16(p) - mean) * gain / unity;
    int32_t magnitude = sample < 0 ? -sample : sample;
    if (magnitude > knee) {
      const int32_t excess = magnitude - knee;
      magnitude = knee + (int64_t)headroom * excess / (headroom + excess);
    }
    pbl_put_le16((uint16_t)(sample < 0 ? -magnitude : magnitude), p);
  }
}

static void prv_playback_done(int result, void *context) {
  RecorderClip *clip = context;
  atomic_store(&clip->playback_result, result);
  prv_release(clip);
}

static void prv_check_playback(void *context) {
  RecorderApp *app = context;
  app->timer = NULL;
  const int result = atomic_load(&app->clip->playback_result);
  if (result == -EINPROGRESS) {
    app->timer = app_timer_register(80, prv_check_playback, app);
    return;
  }
  const bool prepare = app->preparing;
  app->preparing = false;
  app->playing = false;
  if (prepare && app->play_requested) {
    app->play_requested = false;
    prv_submit(app, true);
    return;
  }
  if (result == 0) {
    prv_clip_ready(app);
  } else {
    prv_status(app, prepare ? "Select Play to retry" : "Could not play clip");
  }
}

static void prv_submit(RecorderApp *app, bool play) {
  RecorderClip *clip = app->clip;
  prv_level_clip(clip);
  prv_write_wav_header(clip);
  atomic_store(&clip->playback_result, -EINPROGRESS);
  atomic_fetch_add(&clip->references, 1);
  const int result = pbl_audio_a7682e_cached_wav(clip->id, clip->wav,
                                                 WAV_HEADER_SIZE + clip->samples * SAMPLE_BYTES,
                                                 play, prv_playback_done, clip);
  if (result != 0) {
    atomic_store(&clip->playback_result, result);
    prv_release(clip);
    prv_status(app, !play              ? "Select Play to retry"
                    : result == -EBUSY ? "Speaker busy"
                                       : "Could not play clip");
    return;
  }
  app->preparing = !play;
  app->playing = play;
  prv_status(app, play ? "Playing clip..." : "Preparing clip...");
  prv_check_playback(app);
}

static void prv_play(RecorderApp *app) {
  if (app->playing || app->recording || !app->clip || !app->clip->samples) {
    return;
  }
  if (app->preparing) {
    app->play_requested = true;
    prv_status(app, "Preparing to play...");
    return;
  }
  prv_submit(app, true);
}

static uint16_t prv_rows(MenuLayer *menu, uint16_t section, void *context) {
  return 2;
}

static int16_t prv_height(MenuLayer *menu, MenuIndex *index, void *context) {
  return 52;
}

static void prv_draw(GContext *ctx, const Layer *cell, MenuIndex *index, void *context) {
  RecorderApp *app = context;
  if (index->row == 0) {
    menu_cell_basic_draw(ctx, cell, app->recording ? "Stop" : "Record", NULL, NULL);
  } else {
    const bool available = app->clip && app->clip->samples && !app->recording;
    menu_cell_basic_draw(ctx, cell, "Play", available ? NULL : "Record a clip first", NULL);
  }
}

static void prv_choose(MenuLayer *menu, MenuIndex *index, void *context) {
  RecorderApp *app = context;
  if ((app->playing || app->preparing) && !app->timer) {
    prv_check_playback(app);
  }
  if (index->row == 0) {
    prv_record(app);
  } else {
    prv_play(app);
  }
}

static void prv_main(void) {
  RecorderApp *app = app_zalloc_check(sizeof(*app));
  window_init(&app->window, WINDOW_NAME("Voice Recorder"));
  Layer *root = window_get_root_layer(&app->window);
  GRect bounds;
  layer_get_bounds(root, &bounds);
  GFont title_font = fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD);
  GFont status_font = fonts_get_system_font(FONT_KEY_GOTHIC_18);

  text_layer_init(&app->title, &GRect(8, 13, bounds.size.w - 16, 38));
  text_layer_set_font(&app->title, title_font);
  text_layer_set_text(&app->title, "Voice Recorder");
  layer_add_child(root, text_layer_get_layer(&app->title));

  text_layer_init(&app->status, &GRect(8, 53, bounds.size.w - 16, 38));
  text_layer_set_font(&app->status, status_font);
  text_layer_set_text(&app->status, "Ready");
  layer_add_child(root, text_layer_get_layer(&app->status));

  menu_layer_init(&app->menu, &GRect(0, 97, bounds.size.w, bounds.size.h - 97));
  menu_layer_set_callbacks_by_value(&app->menu, app,
                                    (MenuLayerCallbacks){
                                      .get_num_rows = prv_rows,
                                      .get_cell_height = prv_height,
                                      .draw_row = prv_draw,
                                      .select_click = prv_choose,
                                    });
  menu_layer_set_click_config_onto_window(&app->menu, &app->window);
  layer_add_child(root, menu_layer_get_layer(&app->menu));
  app_window_stack_push(&app->window, false);
  (void)pbl_audio_a7682e_warmup();
  app_event_loop();
  mic_capture_stop();
  pbl_audio_a7682e_cooldown();
  if (app->timer) {
    app_timer_cancel(app->timer);
  }
  prv_release(app->clip);
  app_free(app);
}

const PebbleProcessMd *voice_recorder_app_get_info(void) {
  static const PebbleProcessMdSystem s_info = {
    .common =
        {
          .main_func = prv_main,
          .uuid =
              {0x42, 0x09, 0x5c, 0x12, 0xf1, 0x83, 0x44, 0x1c, 0x84, 0x67, 0xf9, 0x15, 0xc4, 0x5a,
               0xcd, 0x73},
        },
    .name = pbl_i18n_noop("Voice Recorder"),
    .icon_resource_id = RESOURCE_ID_MIC_BANNER_ICON,
  };
  return (const PebbleProcessMd *)&s_info;
}
#endif
