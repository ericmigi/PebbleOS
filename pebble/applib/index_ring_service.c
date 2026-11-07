/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "index_ring_service.h"

#include "event_service_client.h"
#include "index_ring_service_private.h"

#include <kernel/events.h>
#include <process_state/app_state/app_state.h>
#include <syscall/syscall.h>

static void prv_do_handle(PebbleEvent *e, void *context) {
  IndexRingServiceState *state = app_state_get_index_ring_service_state();
  if (state->handler != nullptr) {
    state->handler((IndexRingState)e->index_ring.state);
  }
}

void index_ring_service_subscribe(IndexRingHandler handler) {
  IndexRingServiceState *state = app_state_get_index_ring_service_state();
  state->handler = handler;
  event_service_client_subscribe(&state->info);
}

void index_ring_service_unsubscribe(void) {
  IndexRingServiceState *state = app_state_get_index_ring_service_state();
  event_service_client_unsubscribe(&state->info);
  state->handler = nullptr;
}

IndexRingState index_ring_service_peek(void) {
#ifdef CONFIG_SERVICE_INDEX_RING
  return (IndexRingState)sys_index_ring_get_state();
#else
  return IndexRingStateUp;
#endif
}

void index_ring_service_state_init(IndexRingServiceState *state) {
  *state = (IndexRingServiceState){
    .info = {
      .type = PEBBLE_INDEX_RING_EVENT,
      .handler = prv_do_handle,
    },
  };
}
