/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stddef.h>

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
