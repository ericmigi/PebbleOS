/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stddef.h>

enum {
  TEXT_ENTRY_WORD_MAX = 18,
  TEXT_ENTRY_CANDIDATES = 3
};

// These pointers refer to the immutable dictionary. Unfilled entries are NULL.
void text_entry_complete(const char *word, size_t length, const char *out[TEXT_ENTRY_CANDIDATES]);
const char *text_entry_correct(const char *word, size_t length);

void text_entry_sentence_case(char *text, bool sentence_start);
