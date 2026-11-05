/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>

//! @addtogroup Foundation
//! @{
//!   @addtogroup EventService
//!   @{
//!     @addtogroup IndexRingService
//!
//! \brief Button presses from a nearby Index 01 ring
//!
//! While the "Index Scan" setting (Settings > System) is on, the watch listens for Index 01 rings
//! and reports their button as one input: held while any ring's button is held. A press also
//! launches the Index watchapp if it is not running. Each change can arrive up to about half a
//! second late, and a very short tap may be missed.
//! @{

//! Callback type for ring button events
//! @param pressed true when the button went down, false when it came up
typedef void (*IndexRingHandler)(bool pressed);

//! Subscribe to ring button events.
//! @param handler A callback to be executed when the ring button goes down or up
void index_ring_service_subscribe(IndexRingHandler handler);

//! Unsubscribe from ring button events.
void index_ring_service_unsubscribe(void);

//! Peek at whether the ring button is held right now.
//! @return true if held
bool index_ring_service_peek(void);

//!     @} // end addtogroup IndexRingService
//!   @} // end addtogroup EventService
//! @} // end addtogroup Foundation
