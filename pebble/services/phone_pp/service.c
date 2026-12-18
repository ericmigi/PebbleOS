/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <string.h>

#include <pbl/kernel/assert.h>
#include <pbl/logging/logging.h>
#include <pbl/pp/endpoint.h>
#include <pbl/pp/send.h>
#include <pbl/pp/session.h>
#include <pbl/services/phone_call_util.h>
#include <pbl/services/phone_pp.h>
#include <pbl/util/math.h>

#include <kernel/events.h>

PBL_LOG_MODULE_DEFINE(service_phone_pp, CONFIG_SERVICE_PHONE_PP_LOG_LEVEL);

#define CALLER_NUMBER_LENGTH 32
#define CALLER_NAME_LENGTH   96

static bool s_get_phone_state_enabled;

typedef enum PhoneCallState {
  CallStateIncoming,
  CallStateOutgoing,
  CallStateMissed,
  NumCallStates
} PhoneCallState;

enum PhoneCmd {
  PhoneCmdAnswer = 0x01,
  PhoneCmdHangup = 0x02,
  PhoneCmdGetStateRequest = 0x03,
  PhoneCmdGetStateResponse = 0x83,
  PhoneCmdIncoming = 0x04,
  PhoneCmdOutgoing = 0x05,
  PhoneCmdMissed = 0x06,
  PhoneCmdRing = 0x07,
  PhoneCmdStart = 0x08,
  PhoneCmdEnd = 0x09
};

// The phone sends byte-counted UTF-8 strings, with or without a trailing NUL.
static bool prv_read_field(const uint8_t **cursor, size_t *remaining, char *dest, size_t capacity) {
  if (!*remaining) {
    return false;
  }
  const size_t length = **cursor;
  if (length > *remaining - 1) {
    return false;
  }
  const uint8_t *data = *cursor + 1;
  size_t count = PBL_MIN(length, capacity - 1);
  while (count && count < length && (data[count] & 0xc0) == 0x80) {
    --count;
  }
  memcpy(dest, data, count);
  dest[count] = '\0';
  *cursor = data + length;
  *remaining -= length + 1;
  return true;
}

static void prv_put_call_disconnect_event(void) {
  PebbleEvent e = {
    .type = PEBBLE_PHONE_EVENT,
    .phone = {
      .type = PhoneEventType_Disconnect,
      .source = PhoneCallSource_PP,
      .call_identifier = 0, // Cookie is not yet implemented / used
    }
  };
  event_put(&e);
}

static void prv_put_call_end_event(void) {
  PebbleEvent e = {
    .type = PEBBLE_PHONE_EVENT,
    .phone = {
      .type = PhoneEventType_End,
      .source = PhoneCallSource_PP,
      .call_identifier = 0, // Cookie is not yet implemented / used
    }
  };
  event_put(&e);
}

static void prv_send_phone_command_to_handset(uint8_t cmd, uint8_t *data, unsigned length) {
  static uint8_t buffer[5];
  PBL_ASSERTN(length <= sizeof(buffer) - sizeof(cmd));

  *buffer = cmd;
  memcpy(buffer + sizeof(cmd), data, length);

  // PBL_LOG_DBG("Sending PhoneCmd: %d", cmd);
  struct pbl_pp_session *session = pbl_pp_session_get_system();
  if (!session) {
    // Looks like we disconnected...
    PBL_LOG_ERR("No struct pbl_pp_session for phone command, ending call");
    prv_put_call_disconnect_event();
  } else {
    pbl_pp_send(session, PBL_PP_ENDPOINT_PHONE, buffer, length + sizeof(cmd),
                PBL_PP_DEFAULT_TIMEOUT_MS);
  }
}

void pp_answer_call(uint32_t cookie) {
  prv_send_phone_command_to_handset(PhoneCmdAnswer, (uint8_t *)&cookie, sizeof(cookie));
}

void pp_decline_call(uint32_t cookie) {
  prv_send_phone_command_to_handset(PhoneCmdHangup, (uint8_t *)&cookie, sizeof(cookie));
}

void pp_get_phone_state(void) {
  prv_send_phone_command_to_handset(PhoneCmdGetStateRequest, nullptr, 0);
}

void pp_get_phone_state_set_enabled(bool enabled) {
  s_get_phone_state_enabled = enabled;
}

static bool prv_parse_msg_to_event(const uint8_t *iter, size_t length, PebbleEvent *event_out,
                                   bool is_state_response) {
  uint32_t cookie;
  if (length < 1 + sizeof(cookie)) {
    return false;
  }
  const uint8_t msg_type = *iter++;
  memcpy(&cookie, iter, sizeof(cookie));
  iter += sizeof(cookie);
  length -= 1 + sizeof(cookie);
  bool did_parse = false;

  PebblePhoneCaller *caller = nullptr;
  PhoneEventType type = ~0;

  switch (msg_type) {
    case PhoneCmdIncoming: {
      // Incoming call events from phone state responses only apply to iOS 8 and cause trouble
      if (is_state_response) {
        return false;
      }
      char number[CALLER_NUMBER_LENGTH];
      char name[CALLER_NAME_LENGTH];
      if (!prv_read_field(&iter, &length, number, sizeof(number)) ||
          !prv_read_field(&iter, &length, name, sizeof(name))) {
        PBL_LOG_ERR("Failed to read caller information from 'Incoming' phone event");
        return false;
      }

      type = PhoneEventType_Incoming;
      caller = phone_call_util_create_caller(number, name);
      did_parse = true;
      break;
    }

    case PhoneCmdStart: {
      type = PhoneEventType_Start;
      did_parse = true;
      break;
    }

    case PhoneCmdEnd: {
      type = PhoneEventType_End;
      did_parse = true;
      break;
    }

    case PhoneCmdRing: {
      // We generate rings internally
      // Return here so we don't log / hexdump
      return false;
    }

    case PhoneCmdOutgoing:
      // Return here so we don't log / hexdump
      return false;

    case PhoneCmdMissed:
      // Return here so we don't log / hexdump
      return false;
  }

  if (did_parse) {
    *event_out = (const PebbleEvent){
      .type = PEBBLE_PHONE_EVENT,
      .phone = {
        .type = type,
        .source = PhoneCallSource_PP,
        .call_identifier = cookie,
        .caller = caller,
      }
    };
  } else {
    // Try to catch potentially malformed messages.
    PBL_LOG_ERR("Error parsing phone msg");
    PBL_LOG_HEXDUMP_INFO(iter, length);
  }

  return did_parse;
}

static void prv_parse_msg_and_emit_event(const uint8_t *msg, size_t length,
                                         bool is_state_response) {
  PebbleEvent e;
  if (prv_parse_msg_to_event(msg, length, &e, is_state_response)) {
    event_put(&e);
  }
}

void phone_protocol_msg_callback(struct pbl_pp_session *session, const uint8_t *iter,
                                 size_t length) {
  if (!length) {
    return;
  }
  PBL_LOG_HEXDUMP_DBG(iter, length);

  // Get State Response is basically a list representing the state of current calls. It's
  // conveniently formatted exactly the same as the event messages, so just loop over them and
  // re-use the code that parses these messages:
  if (iter[0] == PhoneCmdGetStateResponse) {
    if (!s_get_phone_state_enabled) {
      return;
    }
    // Eat the command byte:
    --length;
    ++iter;
    uint8_t num_items = 0;
    while (length) {
      // First byte is the length of the item
      uint8_t item_length = *iter++;
      --length;
      ++num_items;
      if (length < item_length) {
        PBL_LOG_ERR("Malformed message");
        break;
      }
      prv_parse_msg_and_emit_event(iter, item_length, true /* is_state_response */);
      iter += item_length;
      length -= item_length;
    }
    if (num_items == 0) {
      // Generate fake call stop if there are no calls, to hide the phone UI in case it's showing
      prv_put_call_end_event();
    }
  } else {
    prv_parse_msg_and_emit_event(iter, length, false /* is_state_response */);
  }
}

#ifndef CONFIG_RECOVERY_FW
PBL_PP_ENDPOINT_DEFINE_MAIN(PBL_PP_ENDPOINT_PHONE, PBL_PP_ACCESS_PRIVATE,
                            phone_protocol_msg_callback);
#endif
