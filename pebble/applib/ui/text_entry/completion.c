/* SPDX-License-Identifier: Apache-2.0 */

#include "completion.h"

#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

// clang-format off
#include "lexicon_en_us.inc"
// clang-format on

struct contraction {
  const char *typed;
  const char *corrected;
};

// Omit ambiguous pairs such as its/it's, were/we're, well/we'll and ill/I'll.
static const struct contraction s_contractions[] = {
  {"arent", "aren't"}, {"couldnt", "couldn't"}, {"didnt", "didn't"},     {"doesnt", "doesn't"},
  {"dont", "don't"},   {"hadnt", "hadn't"},     {"hasnt", "hasn't"},     {"havent", "haven't"},
  {"hows", "how's"},   {"isnt", "isn't"},       {"mightnt", "mightn't"}, {"shouldnt", "shouldn't"},
  {"thats", "that's"}, {"theres", "there's"},   {"theyre", "they're"},   {"theyve", "they've"},
  {"wasnt", "wasn't"}, {"werent", "weren't"},   {"whats", "what's"},     {"wheres", "where's"},
  {"whos", "who's"},   {"wouldnt", "wouldn't"}, {"youll", "you'll"},     {"youre", "you're"},
  {"youve", "you've"},
};

static bool prv_lowercase_word(const char *word, size_t length, bool apostrophe) {
  if (length == 0 || length > TEXT_ENTRY_WORD_MAX || word[0] < 'a' || word[0] > 'z') {
    return false;
  }
  for (size_t i = 1; i < length; i++) {
    if ((word[i] < 'a' || word[i] > 'z') && (!apostrophe || word[i] != '\'')) {
      return false;
    }
  }
  return true;
}

static unsigned prv_bucket(const char *word) {
  return (word[0] - 'a') * 26U + (word[1] - 'a');
}

static bool prv_known(const char *word, size_t length) {
  const unsigned bucket = prv_bucket(word);
  const char *end = s_lexicon + s_buckets[bucket + 1U];
  for (const char *candidate = s_lexicon + s_buckets[bucket]; candidate < end;
       candidate += strlen(candidate) + 1) {
    if (strncmp(word, candidate, length) == 0 && candidate[length] == '\0') {
      return true;
    }
  }
  return false;
}

static const char *prv_contraction(const char *word, size_t length) {
  for (size_t i = 0; i < sizeof(s_contractions) / sizeof(s_contractions[0]); i++) {
    if (strncmp(word, s_contractions[i].typed, length) == 0 &&
        s_contractions[i].typed[length] == '\0') {
      return s_contractions[i].corrected;
    }
  }
  return NULL;
}

void text_entry_complete(const char *word, size_t length, const char *out[TEXT_ENTRY_CANDIDATES]) {
  memset(out, 0, TEXT_ENTRY_CANDIDATES * sizeof(*out));
  if (!prv_lowercase_word(word, length, true)) {
    return;
  }
  if (length == 1) {
    for (size_t i = 0; i < TEXT_ENTRY_CANDIDATES; i++) {
      out[i] = s_lexicon + s_single_letter[word[0] - 'a'][i];
    }
    return;
  }

  // A typed apostrophe filters to the contraction spellings.
  if (memchr(word, '\'', length)) {
    size_t count = 0;
    for (size_t i = 0; i < sizeof(s_contractions) / sizeof(s_contractions[0]); i++) {
      const char *candidate = s_contractions[i].corrected;
      if (strncmp(word, candidate, length) == 0 && candidate[length] != '\0') {
        out[count++] = candidate;
        if (count == TEXT_ENTRY_CANDIDATES) {
          break;
        }
      }
    }
    return;
  }

  const char *contraction = prv_contraction(word, length);
  size_t count = 0;
  if (contraction != NULL) {
    out[count++] = contraction;
  }
  const unsigned bucket = prv_bucket(word);
  const char *end = s_lexicon + s_buckets[bucket + 1U];
  for (const char *candidate = s_lexicon + s_buckets[bucket]; candidate < end;
       candidate += strlen(candidate) + 1) {
    if (strncmp(word, candidate, length) == 0 && candidate[length] != '\0') {
      out[count++] = candidate;
      if (count == TEXT_ENTRY_CANDIDATES) {
        break;
      }
    }
  }
}

static bool prv_one_edit(const char *word, size_t length, const char *candidate, size_t other) {
  if (length > other + 1 || other > length + 1) {
    return false;
  }
  size_t prefix = 0;
  while (prefix < length && prefix < other && word[prefix] == candidate[prefix]) {
    prefix++;
  }
  if (other > length) {
    return memcmp(word + prefix, candidate + prefix + 1, length - prefix) == 0;
  }
  if (length > other) {
    return memcmp(word + prefix + 1, candidate + prefix, other - prefix) == 0;
  }
  if (prefix == length) {
    return false;
  }
  const size_t tail = length - prefix - 1;
  return memcmp(word + prefix + 1, candidate + prefix + 1, tail) == 0 ||
         (tail > 0 && word[prefix] == candidate[prefix + 1] &&
          word[prefix + 1] == candidate[prefix] &&
          memcmp(word + prefix + 2, candidate + prefix + 2, tail - 1) == 0);
}

const char *text_entry_correct(const char *word, size_t length) {
  if (length < 3 || !prv_lowercase_word(word, length, false)) {
    return NULL;
  }
  const char *contraction = prv_contraction(word, length);
  if (contraction != NULL || prv_known(word, length)) {
    return contraction;
  }

  const char *best = NULL;
  size_t best_rank = 0;
  for (size_t rank = 0; rank < sizeof(s_correction_rank) / sizeof(s_correction_rank[0]); rank++) {
    const char *candidate = s_lexicon + s_correction_rank[rank];
    if (prv_one_edit(word, length, candidate, strlen(candidate))) {
      if (best == NULL) {
        best = candidate;
        best_rank = rank;
      } else if (rank < 3 * (best_rank + 1) + 35) {
        return NULL;
      }
    }
  }
  return best;
}

void text_entry_sentence_case(char *text, bool sentence_start) {
  unsigned char *cursor = (unsigned char *)text;
  while (*cursor) {
    if (!isalnum(*cursor) && *cursor < 128) {
      sentence_start |= strchr(".!?\n", *cursor) != NULL;
      cursor++;
      continue;
    }

    unsigned char *word = cursor++;
    bool title_case = true;
    while (isalnum(*cursor) || *cursor >= 128 || *cursor == '\'') {
      title_case &= !isupper(*cursor) && !isdigit(*cursor);
      cursor++;
    }
    const bool personal_pronoun =
        tolower(*word) == 'i' && (cursor == word + 1 || word[1] == '\'' ||
                                  (cursor - word >= 4 && memcmp(word + 1, "\xe2\x80\x99", 3) == 0));
    if (personal_pronoun || (sentence_start && title_case)) {
      *word = (unsigned char)toupper(*word);
    } else if (title_case) {
      *word = (unsigned char)tolower(*word);
    }
    sentence_start = false;
  }
}
