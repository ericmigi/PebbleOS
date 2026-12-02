/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#ifdef CONFIG_APP_INDEX

#include "index_codec.h"

#include <pbl/util/math.h>

static const int16_t s_steps[89] = {
  7,     8,     9,     10,    11,    12,    13,    14,    16,    17,    19,    21,    23,
  25,    28,    31,    34,    37,    41,    45,    50,    55,    60,    66,    73,    80,
  88,    97,    107,   118,   130,   143,   157,   173,   190,   209,   230,   253,   279,
  307,   337,   371,   408,   449,   494,   544,   598,   658,   724,   796,   876,   963,
  1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,  2272,  2499,  2749,  3024,  3327,
  3660,  4026,  4428,  4871,  5358,  5894,  6484,  7132,  7845,  8630,  9493,  10442, 11487,
  12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767,
};
static const int8_t s_index_steps[8] = {-1, -1, -1, -1, 2, 4, 6, 8};

uint8_t index_adpcm_encode_sample(IndexAdpcm *state, int16_t sample) {
  const int32_t step = s_steps[state->index];
  int32_t diff = sample - state->predictor;
  uint8_t code = 0;
  if (diff < 0) {
    code = 8;
    diff = -diff;
  }
  int32_t delta = step >> 3;
  if (diff >= step) {
    code |= 4;
    diff -= step;
    delta += step;
  }
  if (diff >= step >> 1) {
    code |= 2;
    diff -= step >> 1;
    delta += step >> 1;
  }
  if (diff >= step >> 2) {
    code |= 1;
    delta += step >> 2;
  }
  state->predictor = PBL_CLAMP(state->predictor + ((code & 8) ? -delta : delta), INT16_MIN, INT16_MAX);
  state->index = PBL_CLAMP(state->index + s_index_steps[code & 7], 0, 88);
  return code;
}

size_t index_adpcm_encode(IndexAdpcm *state, const int16_t *samples, size_t count, uint8_t *out) {
  size_t written = 0;
  for (size_t i = 0; i + 3 < count; i += 4) {
    const uint8_t low = index_adpcm_encode_sample(state, (samples[i] + samples[i + 1]) >> 1);
    const uint8_t high = index_adpcm_encode_sample(state, (samples[i + 2] + samples[i + 3]) >> 1);
    out[written++] = low | (high << 4);
  }
  return written;
}

int32_t index_level_db10(uint32_t x) {
  uint64_t v = (uint64_t)x + 1;
  int32_t whole = 0;
  while (v >= 2u << whole) {
    whole++;
  }
  // The mantissa in [1, 2) as Q30, then its log2 a bit at a time by squaring.
  uint64_t m = (v << 30) >> whole;
  int32_t log2_q16 = whole << 16;
  for (int32_t bit = 1 << 15; bit; bit >>= 1) {
    m = (m * m) >> 30;
    if (m >= (2ull << 30)) {
      m >>= 1;
      log2_q16 |= bit;
    }
  }
  // 200 log10(2) = 60.206
  return (int32_t)(((int64_t)log2_q16 * 60206) / (65536 * 1000));
}

// Calibration: raise QUIET if room noise shows as bars; MIN_PEAK keeps quiet sound from filling
// the bar.
#define QUIET_DB10    300
#define MIN_PEAK_DB10 550
#define PEAK_FALL     3

uint8_t index_level_update(int32_t *peak_db10, uint32_t rms) {
  const int32_t db = index_level_db10(rms);
  *peak_db10 = PBL_MAX(PBL_MAX(MIN_PEAK_DB10, db), *peak_db10 - PEAK_FALL);
  return PBL_CLAMP((db - QUIET_DB10) * 255 / (*peak_db10 - QUIET_DB10), 0, 255);
}

// Calibration: SILENCE_MS is the pause that ends a question. Speech starts SPEECH_DB10 above the
// floor and lasts while it stays PAUSE_DB10 above it; nothing under the waveform's QUIET_DB10 is
// speech. Until the room is measured it is taken to be quiet, so talking at once counts. A frame
// or two can hold the mic's start-up.
#define EP_WARMUP_MS    210
#define EP_ONSET_MS     140
#define EP_SILENCE_MS   1200
#define EP_NO_SPEECH_MS 8000
#define EP_SPEECH_DB10  120
#define EP_PAUSE_DB10   60
#define EP_MIN_DB10     (QUIET_DB10 - EP_PAUSE_DB10)
// ponytail: noise that jumps SPEECH_DB10 reads as speech until it is the floor, about 8 s.
#define EP_BLOCK_MS     1300
#define EP_NO_FRAMES    INT32_MAX

bool index_endpoint_update(IndexEndpoint *ep, uint32_t rms, int32_t ms) {
  const bool first = ep->elapsed_ms <= EP_WARMUP_MS;
  ep->elapsed_ms += ms;
  if (ep->elapsed_ms <= EP_WARMUP_MS) {
    return false;
  }
  if (first) {
    for (int i = 0; i < INDEX_ENDPOINT_BLOCKS; i++) {
      ep->block_min_db10[i] = EP_NO_FRAMES;
    }
  } else if (ep->block_ms >= EP_BLOCK_MS) {
    ep->block = (ep->block + 1) % INDEX_ENDPOINT_BLOCKS;
    ep->block_min_db10[ep->block] = EP_NO_FRAMES;
    ep->block_ms = 0;
  }
  ep->block_ms += ms;
  const int32_t db = PBL_MAX(index_level_db10(rms), EP_MIN_DB10);
  ep->block_min_db10[ep->block] = PBL_MIN(ep->block_min_db10[ep->block], db);
  int32_t floor_db10 = ep->elapsed_ms <= EP_WARMUP_MS + EP_BLOCK_MS ? EP_MIN_DB10 : EP_NO_FRAMES;
  for (int i = 0; i < INDEX_ENDPOINT_BLOCKS; i++) {
    floor_db10 = PBL_MIN(floor_db10, ep->block_min_db10[i]);
  }
  ep->loud_ms = db >= floor_db10 + EP_SPEECH_DB10 ? ep->loud_ms + ms : 0;
  ep->quiet_ms = db >= floor_db10 + EP_PAUSE_DB10 ? 0 : ep->quiet_ms + ms;
  ep->heard = ep->heard || ep->loud_ms >= EP_ONSET_MS;
  if (!ep->heard) {
    return ep->elapsed_ms >= EP_NO_SPEECH_MS;
  }
  return ep->quiet_ms >= EP_SILENCE_MS;
}

#endif
