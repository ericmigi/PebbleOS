/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stddef.h>

/**
 * @brief Take memory from the board's external RAM.
 *
 * The memory is zeroed, aligned to four bytes and never given back. External RAM is slower than
 * internal RAM and out of reach while flash is erased or written, so it is for bulk state of
 * threads, not for anything an interrupt handler touches.
 *
 * @return The memory, or NULL on a board without external RAM, when the RAM failed its test at
 *         boot, or when not enough of it is left.
 */
void *pbl_psram_alloc(size_t size);

/** @brief Bytes of external RAM on the board: 0 without any, or when it failed its test. */
size_t pbl_psram_size(void);

/** @brief Bytes of external RAM not yet taken. */
size_t pbl_psram_free(void);
