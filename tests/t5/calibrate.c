// Exercise the same keyboard and target code used on the reader.
#include "../../drivers/display/t5/lab/keys.c"

#include <assert.h>
static uint8_t page[3 * FB_BYTES];
static int64_t clock_us = 2000000;
static void event(int count, int x, int y) {
  gt911_frame_t f = {.ts_us = clock_us, .count = count, .pts = {{0, x, y}}};
  keys_input(&f);
  keys_render(page, clock_us, false);
  clock_us += 20000;
}
int main(void) {
  keys_init(page + 2 * FB_BYTES);
  char buf[TEXT_MAX + 2];
  event(1, 29, 548);
  assert(!*state.text && !strcmp(preview_text(&state, buf), "Q"));
  event(1, 76, 548);
  event(1, 76, 548);
  assert(!*state.text && !strcmp(preview_text(&state, buf), "W"));
  event(0, 0, 0);
  assert(!strcmp(state.text, "W"));
  keys_calibrate();
  event(1, 380, 500);
  event(0, 0, 0);
  assert(align.n == 0);
  kb_key_t keys[36];
  unsigned n = build_page_keys(0, false, keys);
  int8_t expected[5] = {15, 3, 13, -2, -5};
  for (int i = 0; i < TARGET_COUNT; i++) {
    int z = 0;
    while (z < 4 && !strchr(zone_keys[z], target_letter(i)))
      ++z;
    assert(z < 4);
    unsigned k = 0;
    while (k < n && keys[k].ch != target_letter(i))
      ++k;
    assert(k < n);
    int x = keys[k].x + keys[k].w / 2 - (i == 1 ? -31 : expected[z]);
    int y = keys[k].y + keys[k].h / 2 + BOT_Y0 + 5;
    event(1, x, y);
    event(1, x + 1, y + 1);
    assert(align.n == i);
    event(0, 0, 0);
  }
  assert(!keys_aligning() && !strcmp(state.text, "W"));
  int8_t profile[5];
  keys_get_profile(profile);
  assert(!memcmp(profile, expected, 5));
  keys_calibrate();
  keys_cancel();
  assert(!keys_aligning());
  keys_clear(clock_us);
  for (int i = 0; i < 480 - 1; i++)
    assert(i + keyboard_dx(i) <= i + 1 + keyboard_dx(i + 1));
  keys_reader_profile();
  for (int i = 0; i < 10; i++) {
    event(1, 287, 618);
    event(0, 0, 0);
  }
  for (int i = 0; i < 10; i++) {
    event(1, 193, 618);
    event(0, 0, 0);
    // J near H. The old rolling average drifted after repeated H and F.
    event(1, 305, 618);
    event(0, 0, 0);
  }
  assert(!strcmp(state.text, "Hhhhhhhhhhfjfjfjfjfjfjfjfjfjfj"));
  assert(keyboard_dx(305) == 7);
  assert(keys_load_profile(profile));
  profile[2] = 100;
  assert(!keys_load_profile(profile));
  keys_get_profile(profile);
  assert(!memcmp(profile, expected, 5));
  keys_clear(clock_us);
  keys_set_alignment(0, 0);
  event(1, 287, 618);
  event(1, 312, 618);
  clock_us -= 15000;
  event(1, 314, 618);
  event(0, 0, 0);
  assert(!strcmp(state.text, "H"));
  puts(
      "Preview, slide, target capture, outlier, cancel, profile, repeated-key and drift tests passed");
}
