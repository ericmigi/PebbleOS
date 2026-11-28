/* SPDX-License-Identifier: Apache-2.0 */

#include <applib/ui/text_entry/completion.h>
#include <clar.h>

void test_text_entry_completion__correction_is_conservative(void) {
  cl_assert_equal_s("the", text_entry_correct("teh", 3));
  cl_assert_equal_s("this", text_entry_correct("thsi", 4));
  cl_assert_equal_s("receive", text_entry_correct("recieve", 7));
  cl_assert(text_entry_correct("there", 5) == NULL);
  cl_assert(text_entry_correct("Gogle", 5) == NULL);
  cl_assert(text_entry_correct("gogle.com", 9) == NULL);
  cl_assert(text_entry_correct("0xabc3", 6) == NULL);
  cl_assert(text_entry_correct("fom", 3) == NULL);
}

void test_text_entry_completion__returns_ordered_prefixes(void) {
  const char *results[TEXT_ENTRY_CANDIDATES];
  text_entry_complete("ther", 4, results);
  cl_assert_equal_s("there", results[0]);
  text_entry_complete("there", 5, results);
  cl_assert_equal_s("therefore", results[0]);
  text_entry_complete("a@", 2, results);
  for (unsigned i = 0; i < TEXT_ENTRY_CANDIDATES; i++) {
    cl_assert(results[i] == NULL);
  }
}

void test_text_entry_completion__inserts_only_unambiguous_apostrophes(void) {
  const char *results[TEXT_ENTRY_CANDIDATES];
  cl_assert_equal_s("how's", text_entry_correct("hows", 4));
  cl_assert_equal_s("don't", text_entry_correct("dont", 4));
  cl_assert_equal_s("you're", text_entry_correct("youre", 5));
  cl_assert(text_entry_correct("its", 3) == NULL);
  cl_assert(text_entry_correct("were", 4) == NULL);
  cl_assert(text_entry_correct("well", 4) == NULL);
  cl_assert(text_entry_correct("how's", 5) == NULL);
  text_entry_complete("hows", 4, results);
  cl_assert_equal_s("how's", results[0]);
  text_entry_complete("how'", 4, results);
  cl_assert_equal_s("how's", results[0]);
}

void test_text_entry_completion__finds_words_outside_the_original_dictionary(void) {
  const char *results[TEXT_ENTRY_CANDIDATES];
  text_entry_complete("microprocess", 12, results);
  cl_assert_equal_s("microprocessor", results[0]);
  cl_assert(text_entry_correct("microprocessor", 14) == NULL);
  text_entry_complete("z", 1, results);
  cl_assert_equal_s("zip", results[0]);
  text_entry_complete("zz", 2, results);
  cl_assert(results[0] == NULL);
}
void test_text_entry_completion__puts_transcript_in_sentence_case(void) {
  char text[] = "This Is A Test. i Know I'm Using NASA's ESP32 With An iPhone!";
  text_entry_sentence_case(text, true);
  cl_assert_equal_s(text, "This is a test. I know I'm using NASA's ESP32 with an iPhone!");

  char continuation[] = "This Is A Continuation";
  text_entry_sentence_case(continuation, false);
  cl_assert_equal_s(continuation, "this is a continuation");
}
