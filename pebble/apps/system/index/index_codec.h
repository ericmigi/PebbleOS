/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stddef.h>
#include <stdint.h>

//! 4-bit IMA ADPCM, mono, low nibble first, no header: the phone's decoder.
typedef struct {
  int32_t predictor;
  int32_t index;
} IndexAdpcm;

//! One 4-bit code for a sample.
uint8_t index_adpcm_encode_sample(IndexAdpcm *state, int16_t sample);

//! 16 kHz samples to 8 kHz ADPCM, each output sample the mean of a pair: one byte per 4 samples
//! (a trailing partial group is dropped).
//! @return bytes written to `out`, which must hold count / 4.
size_t index_adpcm_encode(IndexAdpcm *state, const int16_t *samples, size_t count, uint8_t *out);

//! The waveform's level for a frame's RMS (0..32767), 0..255. `peak_db10` follows the loudest
//! recent sound up at once and eases back down; start it at INDEX_LEVEL_PEAK_START.
uint8_t index_level_update(int32_t *peak_db10, uint32_t rms);

#define INDEX_LEVEL_PEAK_START 550

//! 200 log10(x + 1): dB in tenths.
int32_t index_level_db10(uint32_t x);
