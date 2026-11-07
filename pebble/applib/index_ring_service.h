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
//! and treats their buttons as one. The moment a press is heard, the system starts the
//! microphone for the Index watchapp and opens it; the app's mic_capture_start() then carries on
//! that capture from the press. A press held past about 0.4 s is a hold. A shorter one is a
//! click, which is the phone's (it gets clicks from the ring itself): the system drops the
//! capture and, if the press opened the app, goes back to the watchface. Each change can arrive
//! up to about half a second late.
//! @{

//! The ring's button
typedef enum {
  IndexRingStateUp,     //!< Released, or never pressed
  IndexRingStateDown,   //!< Pressed, not yet a hold: record, but keep it until it is one
  IndexRingStateHeld,   //!< A hold: what was recorded since the press is the user's
} IndexRingState;

//! Callback type for ring button events
//! @param state the new state. Up straight after Down is a click: drop what was recorded.
typedef void (*IndexRingHandler)(IndexRingState state);

//! Subscribe to ring button events.
//! @param handler A callback to be executed on each change
void index_ring_service_subscribe(IndexRingHandler handler);

//! Unsubscribe from ring button events.
void index_ring_service_unsubscribe(void);

//! Peek at the ring's button right now: at launch, the press that opened the app.
//! @return the current state
IndexRingState index_ring_service_peek(void);

//!     @} // end addtogroup IndexRingService
//!   @} // end addtogroup EventService
//! @} // end addtogroup Foundation
