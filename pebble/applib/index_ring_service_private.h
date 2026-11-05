/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include "event_service_client.h"
#include "index_ring_service.h"

typedef struct IndexRingServiceState {
  IndexRingHandler handler;
  EventServiceInfo info;
} IndexRingServiceState;

void index_ring_service_state_init(IndexRingServiceState *state);
