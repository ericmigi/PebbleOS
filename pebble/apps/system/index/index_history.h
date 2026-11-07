/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include "index_layout.h"

#include <stddef.h>
#include <stdint.h>

//! The last turns, saved so the page comes back as it was: a version, a count, then each item's
//! type, widget, text length (2 bytes, little endian) and text.
#define INDEX_HISTORY_TURNS 4
#define INDEX_HISTORY_MAX   (2 + 2 * INDEX_HISTORY_TURNS * (4 + INDEX_TEXT_SIZE))

//! @return bytes written, 0 if `size` is too small
size_t index_history_encode(const IndexItem *items, int count, uint8_t *buf, size_t size);

//! Items are filled with type, widget and text; anything malformed ends the list.
//! @return items decoded, whole turns only
int index_history_decode(const uint8_t *buf, size_t len, IndexItem *items, int max);
