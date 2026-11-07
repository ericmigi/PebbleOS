/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
  IndexWidgetNone, //!< A plain reply bubble
  IndexWidgetBeeper,
  IndexWidgetReminder,
} IndexWidget;

//! An answer card, {widget, text, confirm?, rid?}. Unknown keys are skipped.
typedef struct {
  IndexWidget widget;
  char *text; //!< Unescaped UTF-8, cut to text_size - 1 bytes on a character boundary
  size_t text_size;
  char *confirm; //!< The tool call to allow; empty if the card asks nothing
  size_t confirm_size;
  int32_t rid; //!< The recording the call belongs to
} IndexCard;

//! Drops a UTF-8 character cut short at the end of `s`.
void index_utf8_trim(char *s);

//! Parses a card. Fills `text` and `confirm`, which the caller points at its buffers.
//! @return false on malformed JSON or a card without a string "text".
bool index_json_parse_card(const char *json, size_t len, IndexCard *card);

//! Parses a feed turn, [question, card].
bool index_json_parse_turn(const char *json, size_t len, char *question, size_t question_size,
                           IndexCard *card);
