/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

//! Index 01 ring button input. The Bluetooth scan (or the shell) reports the button state. A
//! press starts a mic pre-roll for the Index watchapp and opens it; the service posts
//! PEBBLE_INDEX_RING_EVENT with each IndexRingState: Down, then Held past HOLD_MS, then Up. A
//! click (Up before Held) drops the pre-roll and goes back to the watchface.

//! Report the ring button state. Callable from any task; repeats are ignored.
void index_ring_report(bool pressed);

//! The ring's button, as an IndexRingState.
uint8_t index_ring_get_state(void);

//! The "Index Scan" setting: whether the watch scans for the ring.
bool index_ring_get_scan_enabled(void);
void index_ring_set_scan_enabled(bool enabled);

//! Called by prefs when the "Index Scan" setting changes.
void index_ring_handle_prefs_changed(void);

//! Implemented by the Bluetooth subsystem: start or stop the ring scan.
void pbl_bt_index01_scan_set(bool enabled);

//! Implemented by the Bluetooth subsystem: scan continuously for the next minute (on), so a
//! press is heard at once, or go back to the idle scan (off).
void pbl_bt_index01_boost(bool on);
