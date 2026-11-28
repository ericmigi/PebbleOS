/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/**
 * Play a complete PCM WAV clip through the T-Deck Pro's cellular module.
 *
 * Frames are played asynchronously. Keep the WAV buffer alive until the
 * completion callback, which runs on the driver thread. Clips can be at most
 * 64 KiB and 10 seconds. The cellular UART and power controls must be dedicated
 * to audio.
 */
int pbl_audio_a7682e_play_wav(const void *wav, size_t size, void (*done)(int, void *),
                              void *context);

/** Start the modem in the background. After 20 idle seconds it powers down. */
int pbl_audio_a7682e_warmup(void);

/** Release the warm modem and remove its cached clip when the current job finishes. */
void pbl_audio_a7682e_cooldown(void);

/**
 * Upload the clip, and optionally play it. A nonzero clip_id identifies immutable WAV
 * contents and allows later calls to skip the upload. The WAV buffer is still required
 * in case the modem has powered down or the clip has been replaced.
 */
int pbl_audio_a7682e_cached_wav(uint32_t clip_id, const void *wav, size_t size, bool play,
                                void (*done)(int, void *), void *context);
