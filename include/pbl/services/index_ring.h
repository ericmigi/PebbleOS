/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>

//! Index 01 ring button input. The Bluetooth scan (or the shell) reports the button state; the
//! service posts PEBBLE_INDEX_RING_EVENT on each change and opens the Index watchapp on a press.

//! Report the ring button state. Callable from any task; repeats are ignored.
void index_ring_report(bool pressed);

//! Whether the ring button is held, as last reported.
bool index_ring_is_pressed(void);

//! The "Index Scan" setting: whether the watch scans for the ring.
bool index_ring_get_scan_enabled(void);
void index_ring_set_scan_enabled(bool enabled);

//! Called by prefs when the "Index Scan" setting changes.
void index_ring_handle_prefs_changed(void);

//! Implemented by the Bluetooth subsystem: start or stop the ring scan.
void pbl_bt_index01_scan_set(bool enabled);
