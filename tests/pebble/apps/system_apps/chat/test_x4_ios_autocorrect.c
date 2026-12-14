/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <string.h>

#include <clar.h>

#include "../../../../pebble/apps/system/chat/ios_autocorrect.h"

void test_x4_ios_autocorrect__fixes_transposition_and_preserves_case(void) {
  ios_ac_result_t res = {0};
  ios_ac_suggest("Teh", 3, &res);
  cl_assert(res.auto_apply);
  cl_assert_equal_s(res.best, "The");
}

void test_x4_ios_autocorrect__fixes_fat_finger_spatial_neighbor(void) {
  // Tap slightly off 'h' toward 'g' on "hello"
  const int16_t xs[5] = {
    (int16_t)((k_key_cx['g' - 'a'] + k_key_cx['h' - 'a']) / 2),
    (int16_t)k_key_cx['e' - 'a'],
    (int16_t)k_key_cx['l' - 'a'],
    (int16_t)k_key_cx['l' - 'a'],
    (int16_t)k_key_cx['o' - 'a'],
  };
  const int16_t ys[5] = {
    (int16_t)k_key_cy['h' - 'a'],
    (int16_t)k_key_cy['e' - 'a'],
    (int16_t)k_key_cy['l' - 'a'],
    (int16_t)k_key_cy['l' - 'a'],
    (int16_t)k_key_cy['o' - 'a'],
  };
  ios_ac_result_t res = {0};
  ios_ac_suggest_spatial("gello", 5, xs, ys, NULL, NULL, &res);
  cl_assert(res.auto_apply);
  cl_assert_equal_s(res.best, "hello");
}

void test_x4_ios_autocorrect__keeps_valid_word(void) {
  ios_ac_result_t res = {0};
  ios_ac_suggest("hello", 5, &res);
  cl_assert(!res.auto_apply);
  cl_assert_equal_s(res.raw, "hello");
}

void test_x4_ios_autocorrect__suggests_bigram_and_next_letter(void) {
  char s0[24], s1[24], s2[24];
  ios_ac_predict_next("how", s0, s1, s2);
  cl_assert(s0[0] != '\0');
  uint8_t bonus[26];
  ios_ac_next_letter_bonus("th", 2, bonus);
  cl_assert(bonus['e' - 'a'] > 0);
}
