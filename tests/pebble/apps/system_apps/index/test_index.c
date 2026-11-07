/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <apps/system/index/index_codec.h>
#include <apps/system/index/index_json.h>
#include <apps/system/index/index_layout.h>
#include <clar.h>

// JSON
////////////////////////////////////////////////////////////////////////////////

static char s_text[64];
static char s_confirm[16];
static IndexCard s_card;

void test_index__initialize(void) {
  s_card = (IndexCard){
    .text = s_text,
    .text_size = sizeof(s_text),
    .confirm = s_confirm,
    .confirm_size = sizeof(s_confirm),
  };
}

static bool prv_card(const char *json) {
  return index_json_parse_card(json, strlen(json), &s_card);
}

void test_index__card_plain(void) {
  cl_assert(prv_card("{\"widget\":\"\",\"text\":\"Hello there\"}"));
  cl_assert_equal_i(s_card.widget, IndexWidgetNone);
  cl_assert_equal_s(s_text, "Hello there");
  cl_assert_equal_s(s_confirm, "");
  cl_assert_equal_i(s_card.rid, 0);
}

void test_index__card_widgets_and_confirm(void) {
  cl_assert(prv_card(" { \"text\" : \"Sent\" , \"widget\" : \"beeper\" } "));
  cl_assert_equal_i(s_card.widget, IndexWidgetBeeper);
  cl_assert(prv_card("{\"widget\":\"reminder\",\"text\":\"x\"}"));
  cl_assert_equal_i(s_card.widget, IndexWidgetReminder);
  cl_assert(prv_card("{\"widget\":\"weather\",\"text\":\"x\"}"));
  cl_assert_equal_i(s_card.widget, IndexWidgetNone);
  cl_assert(prv_card("{\"widget\":\"\",\"text\":\"Allow?\",\"confirm\":\"call_7\",\"rid\":4021}"));
  cl_assert_equal_s(s_confirm, "call_7");
  cl_assert_equal_i(s_card.rid, 4021);
}

void test_index__card_skips_unknown_values(void) {
  cl_assert(
      prv_card("{\"extra\":{\"a\":[1,2.5e3,{\"b\":null}],\"c\":true},\"text\":\"ok\","
               "\"n\":-3,\"confirm\":null,\"f\":false}"));
  cl_assert_equal_s(s_text, "ok");
  cl_assert_equal_s(s_confirm, "");
}

void test_index__card_escapes(void) {
  cl_assert(prv_card("{\"text\":\"a\\nb \\\"q\\\" \\\\ \\/ \\t\"}"));
  cl_assert_equal_s(s_text, "a\nb \"q\" \\ / \t");
  // e-acute, euro, and an emoji as a surrogate pair
  cl_assert(prv_card("{\"text\":\"\\u00e9\\u20AC\\ud83d\\ude00\"}"));
  cl_assert_equal_s(s_text, "\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80");
  // A lone surrogate becomes U+FFFD; \u0000 is dropped
  cl_assert(prv_card("{\"text\":\"\\ud83dx\\u0000y\"}"));
  cl_assert_equal_s(s_text, "\xEF\xBF\xBDxy");
  // Raw UTF-8 passes through
  cl_assert(prv_card("{\"text\":\"caf\xC3\xA9\"}"));
  cl_assert_equal_s(s_text, "caf\xC3\xA9");
}

void test_index__card_truncates_on_character_boundary(void) {
  char json[200];
  // 62 ASCII bytes, then a 2-byte character that would end at byte 64: it must be left out.
  strcpy(json, "{\"text\":\"");
  for (int i = 0; i < 62; i++) {
    strcat(json, "a");
  }
  strcat(json, "\xC3\xA9tail\"}");
  cl_assert(prv_card(json));
  cl_assert_equal_i(strlen(s_text), 62);
  // The same with an escaped character
  strcpy(json, "{\"text\":\"");
  for (int i = 0; i < 61; i++) {
    strcat(json, "a");
  }
  strcat(json, "\\u20ac\"}");
  cl_assert(prv_card(json));
  cl_assert_equal_i(strlen(s_text), 61);
}

void test_index__card_malformed(void) {
  const char *bad[] = {
    "",
    "{",
    "{}",
    "[]",
    "\"text\"",
    "{\"text\":\"unterminated}",
    "{\"text\":\"x\",}",
    "{\"text\":\"x\"} trailing",
    "{\"text\":\"bad \\q escape\"}",
    "{\"text\":\"bad \\u12g4\"}",
    "{\"text\":\"ctl \x01\"}",
    "{\"text\":5}",
    "{\"widget\":\"beeper\"}",
    "{\"text\" \"x\"}",
    "{\"a\":[[[[[[[[[[[1]]]]]]]]]]],\"text\":\"x\"}",
    "{\"text\":\"x\",\"rid\":-}",
    "{\"text\":\"trunc\xC3",
  };
  for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
    cl_assert_(!prv_card(bad[i]), bad[i]);
  }
}

void test_index__turn(void) {
  char question[32];
  const char *json = "[\"What's on today?\",{\"widget\":\"reminder\",\"text\":\"Dentist at 3\"}]";
  cl_assert(index_json_parse_turn(json, strlen(json), question, sizeof(question), &s_card));
  cl_assert_equal_s(question, "What's on today?");
  cl_assert_equal_i(s_card.widget, IndexWidgetReminder);
  cl_assert_equal_s(s_text, "Dentist at 3");

  const char *bad[] = {
    "[\"q\"]",
    "[\"q\",{\"text\":\"a\"},3]",
    "[1,{\"text\":\"a\"}]",
    "{\"text\":\"a\"}",
  };
  for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
    cl_assert_(!index_json_parse_turn(bad[i], strlen(bad[i]), question, sizeof(question), &s_card),
               bad[i]);
  }
}

// ADPCM
////////////////////////////////////////////////////////////////////////////////

// The phone's decoder (standard IMA ADPCM, low nibble first).
static const int s_steps[89] = {
  7,     8,     9,     10,    11,    12,    13,    14,    16,    17,    19,    21,    23,
  25,    28,    31,    34,    37,    41,    45,    50,    55,    60,    66,    73,    80,
  88,    97,    107,   118,   130,   143,   157,   173,   190,   209,   230,   253,   279,
  307,   337,   371,   408,   449,   494,   544,   598,   658,   724,   796,   876,   963,
  1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,  2272,  2499,  2749,  3024,  3327,
  3660,  4026,  4428,  4871,  5358,  5894,  6484,  7132,  7845,  8630,  9493,  10442, 11487,
  12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767,
};

static void prv_decode(const uint8_t *in, size_t bytes, int16_t *out) {
  static const int index_steps[16] = {-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8};
  int predictor = 0, index = 0;
  for (size_t i = 0; i < bytes * 2; i++) {
    const int code = (i & 1) ? in[i / 2] >> 4 : in[i / 2] & 0xF;
    const int step = s_steps[index];
    int diff = step >> 3;
    if (code & 4)
      diff += step;
    if (code & 2)
      diff += step >> 1;
    if (code & 1)
      diff += step >> 2;
    predictor += (code & 8) ? -diff : diff;
    predictor = predictor < -32768 ? -32768 : predictor > 32767 ? 32767 : predictor;
    index += index_steps[code];
    index = index < 0 ? 0 : index > 88 ? 88 : index;
    out[i] = predictor;
  }
}

void test_index__adpcm_round_trip(void) {
  enum {
    N = 3200
  }; // 0.2 s at 16 kHz
  int16_t *in = malloc(N * sizeof(int16_t));
  uint8_t *coded = malloc(N / 4);
  int16_t *decoded = malloc(N / 2 * sizeof(int16_t));
  for (int i = 0; i < N; i++) {
    in[i] = (int16_t)(8000 * sin(2 * M_PI * 440 * (i / 2) / 8000.0) +
                      3000 * sin(2 * M_PI * 1250 * (i / 2) / 8000.0));
  }
  IndexAdpcm state = {};
  cl_assert_equal_i(index_adpcm_encode(&state, in, N, coded), N / 4);
  prv_decode(coded, N / 4, decoded);
  // After the step size has caught up (~20 ms), the decoded signal tracks the input closely.
  double signal = 0, noise = 0;
  for (int i = 160; i < N / 2; i++) {
    const double expected = in[2 * i];
    signal += expected * expected;
    noise += (decoded[i] - expected) * (decoded[i] - expected);
  }
  cl_assert(10 * log10(signal / noise) > 20.0);
  // The encoder's predictor matches the decoder's.
  cl_assert_equal_i(state.predictor, decoded[N / 2 - 1]);
  free(in);
  free(coded);
  free(decoded);
}

void test_index__adpcm_averages_pairs_and_drops_partial_groups(void) {
  const int16_t in[6] = {1000, 3000, 2000, 2000, 5, 5};
  IndexAdpcm a = {}, b = {};
  uint8_t out[2] = {0xAA, 0xAA};
  cl_assert_equal_i(index_adpcm_encode(&a, in, 6, out), 1);
  cl_assert_equal_i(out[1], 0xAA);
  const uint8_t low = index_adpcm_encode_sample(&b, 2000);
  const uint8_t high = index_adpcm_encode_sample(&b, 2000);
  cl_assert_equal_i(out[0], low | (high << 4));
}

void test_index__adpcm_saturates(void) {
  IndexAdpcm state = {};
  for (int i = 0; i < 2000; i++) {
    index_adpcm_encode_sample(&state, (i / 50) % 2 ? INT16_MAX : INT16_MIN);
    cl_assert(state.index >= 0 && state.index <= 88);
  }
}

// Level
////////////////////////////////////////////////////////////////////////////////

void test_index__level_db(void) {
  const uint32_t values[] = {0, 1, 9, 99, 999, 4095, 32767};
  for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); i++) {
    const double expected = 200 * log10(values[i] + 1.0);
    cl_assert(fabs(index_level_db10(values[i]) - expected) <= 1.0);
  }
}

void test_index__level_mapping(void) {
  int32_t peak = INDEX_LEVEL_PEAK_START;
  // Quiet: nothing.
  cl_assert_equal_i(index_level_update(&peak, 20), 0);
  cl_assert_equal_i(peak, INDEX_LEVEL_PEAK_START);
  // Loud: full height, and the peak follows it up at once.
  cl_assert_equal_i(index_level_update(&peak, 30000), 255);
  const int32_t loud = peak;
  cl_assert(loud > 850);
  // Then it eases down 0.3 dB a poll; the same sound reads a little higher each time.
  const uint8_t first = index_level_update(&peak, 3000);
  cl_assert_equal_i(peak, loud - 3);
  const uint8_t second = index_level_update(&peak, 3000);
  cl_assert(second >= first && first > 0 && first < 255);
}

// Layout
////////////////////////////////////////////////////////////////////////////////

static const IndexMetrics s_metrics = {
  .header_height = 20,
  .dock_top = 179,
  .line_height = 24,
  .text_top = 10,
  .text_descender = 4,
};

static IndexItem s_items[4];

static void prv_item(int i, IndexItemType type, int16_t h, uint8_t lines) {
  s_items[i] = (IndexItem){.type = type, .h = h, .lines = lines};
}

void test_index__stack_short_page_sits_by_the_dock(void) {
  prv_item(0, IndexItemQuery, 40, 1);
  prv_item(1, IndexItemReply, 40, 1);
  const int16_t content = index_layout_stack(s_items, 2, &s_metrics);
  cl_assert_equal_i(content, s_metrics.dock_top);
  // Bottom of the last item is a gap above the dock.
  cl_assert_equal_i(s_items[1].y + s_items[1].h + INDEX_GAP, s_metrics.dock_top);
  cl_assert_equal_i(s_items[1].y - s_items[0].y, 40 + INDEX_GAP);
  cl_assert_equal_i(index_layout_max_offset(content, &s_metrics), 0);
  cl_assert_equal_i(index_layout_rest_offset(s_items, 2, 1, content, &s_metrics), 0);
  int16_t stop;
  cl_assert(!index_layout_next_stop(s_items, 2, content, 0, true, &s_metrics, &stop));
  cl_assert(!index_layout_next_stop(s_items, 2, content, 0, false, &s_metrics, &stop));
}

void test_index__rest_offset_keeps_the_question_in_view(void) {
  // A one-line question, then a long answer: resting on the answer's bottom would scroll the
  // question away, so the question's last line stays under the header.
  prv_item(0, IndexItemReply, 300, 12);
  prv_item(1, IndexItemQuery, 40, 1);
  prv_item(2, IndexItemReply, 400, 16);
  const int16_t content = index_layout_stack(s_items, 3, &s_metrics);
  cl_assert_equal_i(s_items[0].y, 28);
  cl_assert_equal_i(content, 28 + 300 + 8 + 40 + 8 + 400 + 8);
  const int16_t rest = index_layout_rest_offset(s_items, 3, 2, content, &s_metrics);
  const int16_t peek = s_items[1].y + s_items[1].h - 24 - INDEX_BUBBLE_TEXT_GAP;
  cl_assert_equal_i(rest, peek - 20 - 4);
  // A short answer rests on its bottom instead.
  prv_item(2, IndexItemReply, 40, 1);
  const int16_t short_content = index_layout_stack(s_items, 3, &s_metrics);
  cl_assert_equal_i(index_layout_rest_offset(s_items, 3, 2, short_content, &s_metrics),
                    index_layout_max_offset(short_content, &s_metrics));
  // Out of range: the end.
  cl_assert_equal_i(index_layout_rest_offset(s_items, 0, 0, short_content, &s_metrics),
                    index_layout_max_offset(short_content, &s_metrics));
}

void test_index__next_stop_pages_long_text(void) {
  prv_item(0, IndexItemQuery, 40, 1);
  prv_item(1, IndexItemReply, 400, 16);
  const int16_t content = index_layout_stack(s_items, 2, &s_metrics);
  const int16_t max = index_layout_max_offset(content, &s_metrics);
  cl_assert(max > 0);
  // From the top, Down steps forward through the answer and ends at the bottom.
  int16_t at = 0, stop, steps = 0;
  while (index_layout_next_stop(s_items, 2, content, at, true, &s_metrics, &stop)) {
    cl_assert(stop > at + 4);
    cl_assert(stop <= max);
    // A page never jumps further than the space between header and dock.
    cl_assert(stop - at <= s_metrics.dock_top - s_metrics.header_height);
    at = stop;
    steps++;
    cl_assert(steps < 20);
  }
  cl_assert_equal_i(at, max);
  cl_assert(steps >= 2);
  // And Up walks back to the top.
  steps = 0;
  while (index_layout_next_stop(s_items, 2, content, at, false, &s_metrics, &stop)) {
    cl_assert(stop < at - 4);
    at = stop;
    cl_assert(++steps < 20);
  }
  cl_assert_equal_i(at, 0);
}

void test_index__collapse_newlines(void) {
  char text[32];
  strcpy(text, "\n\nAllow?\r\n\n\nPress Select.\n\n");
  index_layout_collapse_newlines(text);
  cl_assert_equal_s(text, "Allow?\nPress Select.");
  strcpy(text, "");
  index_layout_collapse_newlines(text);
  cl_assert_equal_s(text, "");
  strcpy(text, "\n\n");
  index_layout_collapse_newlines(text);
  cl_assert_equal_s(text, "");
}

void test_index__utf8_trim_drops_a_cut_character(void) {
  char cut[] = "ab\xE2\x82";
  index_utf8_trim(cut);
  cl_assert_equal_s(cut, "ab");

  char whole[] = "ab\xE2\x82\xAC";
  index_utf8_trim(whole);
  cl_assert_equal_s(whole, "ab\xE2\x82\xAC");

  char ascii[] = "abc";
  index_utf8_trim(ascii);
  cl_assert_equal_s(ascii, "abc");
}
